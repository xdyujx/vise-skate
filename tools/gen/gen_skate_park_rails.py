"""Grind rails of the ss_24 skate park and rail templates for props, from the game's own drawables (2026-12-08, v2).

Writes
  - generated/data/park_rails.bin (2026-12-09 runtime-data; magic SKPR, installed to plugins/skate/data/, loaded by
    the plugin at startup): world rails, per-archetype rail templates in the prop's local space and the park's static
    prop placements. vise-skate world_rails.cpp emits each rail as a thin box in the runtime's host world (PORT.md
    sections 18, 22). Payload after the 32-byte header of skate_datafile.py (entry count = park rails):
      per park rail: f32 ax, ay, az, bx, by, bz, width, str src, u8 kind
      u32 template rail count, per rail: f32 ax, ay, az, bx, by, bz, width (prop space)
      u32 template count, per template: u64 model (name64), u32 joaat, str name, u16 first, u16 count
      u32 static prop count, per placement: u64 model, f32 x, y, z, qx, qy, qz, qw
    Floats are the header's decimal text packed as binary32 (bit-identical to the old compiled-in tables).
  - generated/include/park_rails_data.hpp: the same tables as C++ (kParkRails, kRailTemplates / kTemplateRails,
    kStaticProps): the reference for tests/skate_data_test.cpp and the input of gen_skate_map_rails.py,
    gen_skate_park_prebake.py and tools/automesh/edges_harness; not compiled into the plugin.
  - generated/data/park_assets.json: inventory of the park's ymap entities, archetypes, drawables, collision files,
    the quaternion check and a map-wide search for skate-like props.
  - extracted/_analysis/skatepark/gen_skate_park_rails.log (this run's output).

Data [static, 1.0.2.1]
  - Entities: every ymap in extracted/_analysis/skatepark/ss_24_meta/ (copies of levels.rpf/.../suburbs_south/
    ss_metadata.rpf). Entity record (stride 0x90), offsets from the name64 R: quaternion (x, y, z, w) at R - 0x10,
    name64 at R, position at R + 0x18, archetype joaat at R + 0x24, flags at R + 0x28, scale xy / z at R + 0x34 /
    R + 0x38. Names: vicerpf whatis (cached in extracted/_analysis/skatepark/names_cache.json).
  - **The ymap quaternion is the inverse of the world rotation** (RAGE CEntityDef convention): with the conjugate
    every one of the 11 park benches (prop_am_bench_22a) stands with all its foot vertices on the park's ground mesh;
    with the raw quaternion 5 of 11 float or sink (quaternion_check() below, logged). The 9 park structures have
    identity rotation, so the v1 table was not affected.
  - Meshes: vicerpf convert -> glTF (Y-up = game (x, z, -y)); mesh 0 only (the highest LOD). No node transforms.
  - Static collision (ss_merged.rpf ss_24_*.zbn / hi@ss_24_*.zbn) is not decoded (vicerpf does not convert bounds).
    In game the v1 rails on the stairs / flat bars / ledge bars were found in GTA's collision within 0-2.6 cm of the
    visual top (vise.log verify lines 2026-12-08), so the visual meshes are used.

Method (v2)
  1. Runtime lips: the park's visual meshes (9 structures, world space) go through tools/gen/skate_rail_census
     (the SkateV runtime's own rails.rs: walkable faces, convex lip with a clean drop, buried trimming, merge, chain,
     dedupe), i.e. exactly what the runtime would accept if it had GTA's full geometry.
  2. Narrow tops: a lip with a second lip 2-32 cm beside it at the same height (|dz| < 4 cm) is the top of a bar /
     tube / narrow ledge (drop on both sides). Their centre line (mid of the pair) is a rail. Ledges (one lip) are
     left to vise-skate's live ground / wall sampling.
  3. v1 tubes: the v1 RANSAC tube method adds rails the lip pass misses, unless a kept rail lies within 0.46 m above
     (a railing's lower bars) or already covers them (6 cm).
  4. Props: archetypes in or near the park whose names look grindable (benches, concrete barriers, blocks, rails,
     pipes, ...) get a template: steps 1-2 over the drawable in its own space, rails at least 0.15 m above its base.
     Each static placement (conjugated quaternion, scale) adds world rails; in game, objects found near the player
     with a template model are placed from their live transform (world_rails.cpp, itemset scan).

Run: python -I tools/gen/gen_skate_park_rails.py   (from anywhere; needs game/ and the census tool built:
     cd tools/gen/skate_rail_census && cargo build --release)
"""
import json
import math
import os
import random
import re
import struct
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import skate_paths as P  # noqa: E402  (game dump, vicerpf, generated/ paths: setup.ps1)
import skate_datafile as DF  # noqa: E402  (runtime data files: header, CRC, build)
ROOT = P.WORKROOT  # extraction caches live under generated/work
VICERPF = P.VICERPF
CENSUS = P.CENSUS
PARK_DIR = os.path.join(ROOT, 'extracted', '_analysis', 'skatepark')
META = os.path.join(PARK_DIR, 'ss_24_meta')
GLB_DIR = os.path.join(PARK_DIR, 'glb')
WORK = os.path.join(PARK_DIR, 'census')
MERGED = P.GAME + '/levels.rpf/levels/americas/map/environment/island_01/city/suburbs_south/ss_merged.rpf'
OUT = os.path.join(P.INCLUDE, 'park_rails_data.hpp')
OUT_BIN = os.path.join(P.DATA, 'park_rails.bin')
INVENTORY = os.path.join(P.DATA, 'park_assets.json')
NAMES_CACHE = os.path.join(PARK_DIR, 'names_cache.json')
DRAWABLE_CACHE = os.path.join(PARK_DIR, 'drawables_cache.json')

NAMES = ['ss_24_ground_structure_01'] + ['ss_24_ground_structure_01_' + s for s in
                                         ('a', 'b', 'c', 'd', 'e', 'f', 'railsa', 'railsb')]
# The park (x -1011..-949, y 53..164, notes/2026-12-08-markers-gameui.md) plus a margin for the props around it.
PARK_BOUNDS = (-1018.0, -944.0, 44.0, 168.0)
GRINDABLE = re.compile(r'bench|barrier_concrete|cement_block|breezeblock|_rail|railing|pipe_0|planter|ledge|kerb|'
                       r'curb|picnic|busstop|bollard|step')
MAP_PATTERNS = ['*skate*', '*handrail*', '*kicker*', '*grind*', '*funbox*', '*halfpipe*', '*quarterpipe*',
                'prop_*bench*', 'prop_*barrier_concrete*', 'prop_*planter*', 'prop_*fence_rail*', 'ss_24_*']

MIN_RAIL = 0.61      # Skate MIN_RAIL 24 in
CLEARANCE = 0.46     # Skate BURIED_CLEARANCE 18 in
MIN_DROP = 0.10      # Skate MIN_DROP is 3 in (7.6 cm); 10 cm here for margin
SIDE_OUT = 0.06      # drop probes this far past the bar's half width
MAX_WIDTH = 0.30
INLIER = 0.05
STEP = 0.10
MAX_SLOPE = 0.7
PAIR_MIN, PAIR_MAX, PAIR_DZ = 0.02, 0.32, 0.04   # narrow top: second lip this far beside, this level
PROP_MIN_HEIGHT = 0.15                          # template rails at least this far above the prop's base


def name64(name):
    out = subprocess.run([VICERPF, 'hash', name], capture_output=True, text=True, check=True).stdout
    for line in out.splitlines():
        if 'name64' in line:
            return int(line.split()[1], 16)
    raise RuntimeError('no name64 for ' + name)


def find_entities():
    ents = {}
    keys = {name64(n): n for n in NAMES}
    for f in sorted(os.listdir(META)):
        if not f.startswith('ss_24_hd'):
            continue
        d = open(os.path.join(META, f), 'rb').read()
        for k, n in keys.items():
            i = d.find(struct.pack('<Q', k))
            while i >= 0x10:
                q = struct.unpack_from('<4f', d, i - 0x10)
                p = struct.unpack_from('<3f', d, i + 0x18)
                if -1100 < p[0] < -900 and 0 < p[1] < 250 and abs(sum(c * c for c in q) - 1) < 1e-3:
                    ents.setdefault(n, []).append((p, q, f))
                i = d.find(struct.pack('<Q', k), i + 1)
    return ents


def glb_path(name):
    return os.path.join(GLB_DIR, 'levels.rpf', 'levels', 'americas', 'map', 'environment', 'island_01', 'city',
                        'suburbs_south', 'ss_merged.rpf', name + '.zdr.glb')


def ensure_glb(name):
    if not os.path.exists(glb_path(name)):
        subprocess.run([VICERPF, 'convert', MERGED + '/' + name + '.zdr', '-o', GLB_DIR], cwd=ROOT, check=True,
                       capture_output=True)


def load_glb(path):
    d = open(path, 'rb').read()
    jl = struct.unpack_from('<I', d, 12)[0]
    j = json.loads(d[20:20 + jl])
    bo = 20 + jl
    bl = struct.unpack_from('<I', d, bo)[0]
    return j, d[bo + 8:bo + 8 + bl]


def accessor(j, b, i):
    a = j['accessors'][i]
    v = j['bufferViews'][a['bufferView']]
    off = v.get('byteOffset', 0) + a.get('byteOffset', 0)
    n = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4}[a['type']]
    fmt = {5126: 'f', 5123: 'H', 5125: 'I', 5121: 'B'}[a['componentType']]
    st = v.get('byteStride', struct.calcsize(fmt) * n)
    return [struct.unpack_from('<' + fmt * n, b, off + k * st) for k in range(a['count'])]


def qconj(q):
    return (-q[0], -q[1], -q[2], q[3])


def qrot(q, v):
    x, y, z, w = q
    # v' = v + 2w (q x v) + 2 q x (q x v)
    cx, cy, cz = y * v[2] - z * v[1], z * v[0] - x * v[2], x * v[1] - y * v[0]
    ccx, ccy, ccz = y * cz - z * cy, z * cx - x * cz, x * cy - y * cx
    return (v[0] + 2 * (w * cx + ccx), v[1] + 2 * (w * cy + ccy), v[2] + 2 * (w * cz + ccz))


def load_world(ents):
    """[(name, prim, verts(world), tris(index triples))]"""
    prims = []
    for n in NAMES:
        if n not in ents:
            print('missing entity', n)
            continue
        ensure_glb(n)
        j, b = load_glb(glb_path(n))
        for (p, q, _) in ents[n]:
            qw = qconj(q)  # ymap rotations are stored inverted (checked: see quaternion_check)
            for m in j['meshes'][:1]:  # mesh 0 = the highest LOD vicerpf writes
                for pi, pr in enumerate(m['primitives']):
                    loc = [(g[0], -g[2], g[1]) for g in accessor(j, b, pr['attributes']['POSITION'])]
                    wv = [tuple(a + c for a, c in zip(qrot(qw, v), p)) for v in loc]
                    idx = [t[0] for t in accessor(j, b, pr['indices'])]
                    tris = [(idx[k], idx[k + 1], idx[k + 2]) for k in range(0, len(idx) - 2, 3)]
                    prims.append((n, pi, wv, tris))
    return prims


class TriGrid:
    def __init__(self, tris, cell=1.0):
        self.cell = cell
        self.tris = tris
        self.g = {}
        for i, t in enumerate(tris):
            xs = [v[0] for v in t]
            ys = [v[1] for v in t]
            for cx in range(math.floor(min(xs) / cell), math.floor(max(xs) / cell) + 1):
                for cy in range(math.floor(min(ys) / cell), math.floor(max(ys) / cell) + 1):
                    self.g.setdefault((cx, cy), []).append(i)

    def vertical(self, x, y):
        """z of every triangle crossing the vertical line at (x, y)."""
        out = []
        for i in self.g.get((math.floor(x / self.cell), math.floor(y / self.cell)), ()):
            a, b, c = self.tris[i]
            d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1])
            if abs(d) < 1e-12:
                continue
            l1 = ((b[1] - c[1]) * (x - c[0]) + (c[0] - b[0]) * (y - c[1])) / d
            l2 = ((c[1] - a[1]) * (x - c[0]) + (a[0] - c[0]) * (y - c[1])) / d
            l3 = 1 - l1 - l2
            if min(l1, l2, l3) >= -1e-6:
                out.append(l1 * a[2] + l2 * b[2] + l3 * c[2])
        return out


def components(verts, tris):
    par = list(range(len(verts)))

    def f(a):
        while par[a] != a:
            par[a] = par[par[a]]
            a = par[a]
        return a
    for t in tris:
        r = f(t[0])
        par[f(t[1])] = r
        par[f(t[2])] = f(t[0])
    seen = {}
    for i, v in enumerate(verts):
        k = (round(v[0], 2), round(v[1], 2), round(v[2], 2))
        if k in seen:
            par[f(i)] = f(seen[k])
        else:
            seen[k] = i
    groups = {}
    for i in range(len(verts)):
        groups.setdefault(f(i), []).append(verts[i])
    # A slab (ground, deck, ramp face) has a broad up-facing triangle: its smallest plan altitude > 0.3 m. Tubes and
    # bars are made of narrow triangles.
    slab = set()
    for t in tris:
        a, b, c = verts[t[0]], verts[t[1]], verts[t[2]]
        e1 = (b[0] - a[0], b[1] - a[1], b[2] - a[2])
        e2 = (c[0] - a[0], c[1] - a[1], c[2] - a[2])
        nx, ny, nz = e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]
        nl = math.sqrt(nx * nx + ny * ny + nz * nz)
        if nl < 1e-9 or abs(nz) / nl < 0.65:
            continue
        area2 = abs(nz)  # twice the plan area
        longest = max(math.hypot(b[0] - a[0], b[1] - a[1]), math.hypot(c[0] - b[0], c[1] - b[1]),
                      math.hypot(a[0] - c[0], a[1] - c[1]))
        if longest > 0 and area2 / longest > 0.3:
            slab.add(f(t[0]))
    # long triangle edges (a straight tube has vertices only at its ends) are sampled every 0.1 m, so a run's
    # coverage is continuous
    for t in tris:
        g = groups[f(t[0])]
        for k in range(3):
            a, b = verts[t[k]], verts[t[(k + 1) % 3]]
            n = int(math.dist(a, b) / 0.1)
            for s in range(1, n):
                g.append(tuple(a[c] + (b[c] - a[c]) * s / n for c in range(3)))
    return [(g, r in slab) for r, g in groups.items()]


def ransac_lines(pts, rng):
    """Straight plan runs: [(origin xy, unit dir xy, inlier points)]. Lines are scored by the longest stretch they
    cover without a gap > 0.4 m (curved rails come out as chords within INLIER)."""
    out = []
    pts = list(pts)
    while len(pts) >= 6:
        best = None
        tries = 0
        for _ in range(4000):
            a, b = rng.sample(pts, 2)
            dx, dy = b[0] - a[0], b[1] - a[1]
            L = math.hypot(dx, dy)
            if L < 0.3:
                continue
            tries += 1
            if tries > 400:
                break
            ux, uy = dx / L, dy / L
            inl = [p for p in pts if abs((p[0] - a[0]) * -uy + (p[1] - a[1]) * ux) < INLIER]
            ts = sorted((p[0] - a[0]) * ux + (p[1] - a[1]) * uy for p in inl)
            cover, start = 0.0, ts[0]
            for k in range(1, len(ts)):
                if ts[k] - ts[k - 1] > 0.4:
                    start = ts[k]
                cover = max(cover, ts[k] - start)
            score = (round(cover, 1), len(inl))
            if best is None or score > best[0]:
                best = (score, a, (ux, uy), inl)
        if best is None or best[0][0] < 0.6 or best[0][1] < 6:
            break
        _, a, u, inl = best
        out.append((a, u, inl))
        s = set(map(id, inl))
        pts = [p for p in pts if id(p) not in s]
    return out


def split_runs(a, u, inl):
    ts = sorted(((p[0] - a[0]) * u[0] + (p[1] - a[1]) * u[1], p) for p in inl)
    runs, cur = [], [ts[0]]
    for t in ts[1:]:
        if t[0] - cur[-1][0] > 0.4:
            runs.append(cur)
            cur = []
        cur.append(t)
    runs.append(cur)
    return [r for r in runs if r[-1][0] - r[0][0] >= 0.6 and len(r) >= 6]


def top_pieces(run):
    """Upper envelope (max z per bin) split into straight pieces: [(t0, z0, t1, z1)]."""
    t0 = run[0][0]
    bins = {}
    for t, p in run:
        k = int((t - t0) / STEP)
        bins[k] = max(bins.get(k, -1e9), p[2])
    pts = sorted((t0 + (k + 0.5) * STEP, z) for k, z in bins.items())
    pts[0] = (run[0][0], pts[0][1])
    pts[-1] = (run[-1][0], pts[-1][1])

    def dp(seg):
        (ta, za), (tb, zb) = seg[0], seg[-1]
        worst, wi = 0, -1
        for i, (t, z) in enumerate(seg[1:-1], 1):
            zz = za + (zb - za) * (t - ta) / max(tb - ta, 1e-6)
            if abs(z - zz) > worst:
                worst, wi = abs(z - zz), i
        if worst <= 0.03 or len(seg) < 3:
            return [(ta, za, tb, zb)]
        return dp(seg[:wi + 1]) + dp(seg[wi:])
    return dp(pts)




def tube_rails(prims, grid, rng):
    """v1 method (tubes / bars as separate non-slab pieces; RANSAC plan lines, top envelope, drop + clearance checks
    against the visual meshes). Returns rails before dedupe, each dict(src, a, b, w)."""
    rails = []
    skipped_slabs = 0
    for (n, pi, verts, tris) in prims:
        for comp, slab in components(verts, tris):
            if len(comp) < 6:
                continue
            # Ground / deck / ramp slabs: rails are modelled as separate tubes and bars, and a slab's long edges are
            # ledges (world_walls / world_fine find those). Skipped: RANSAC over them is slow.
            if slab:
                skipped_slabs += 1
                continue
            for a, u, inl in ransac_lines(comp, rng):
                # the component's points with their position along / across the line
                tp = [((p[0] - a[0]) * u[0] + (p[1] - a[1]) * u[1], (p[0] - a[0]) * -u[1] + (p[1] - a[1]) * u[0], p[2])
                      for p in comp]
                for run in split_runs(a, u, inl):
                    for (ta, za, tb, zb) in top_pieces(run):
                        L = tb - ta
                        if L < MIN_RAIL or abs(zb - za) > MAX_SLOPE * L:
                            continue
                        # The bar's real plan width: the component's points near the line (0.2 m) in its upper 12 cm
                        # (a RANSAC band is only 2 x INLIER wide; posts below are left out). The line is re-centred on
                        # it, so lines found on both flanks of one tube coincide (dedupe).
                        band = [q for (t, q, z) in tp if ta <= t <= tb and abs(q) <= 0.2
                                and z >= za + (zb - za) * (t - ta) / L - 0.12]
                        if not band:
                            continue
                        width = max(band) - min(band)
                        if width > MAX_WIDTH:
                            continue
                        off = (max(band) + min(band)) * 0.5
                        ox, oy = a[0] - u[1] * off, a[1] + u[0] * off
                        # sample every STEP: drop on both sides, nothing above
                        steps = max(1, int(L / STEP))
                        ok = []
                        for s in range(steps + 1):
                            t = ta + L * s / steps
                            z = za + (zb - za) * s / steps
                            x, y = ox + u[0] * t, oy + u[1] * t
                            good = True
                            for side in (-1, 1):
                                d = side * (width * 0.5 + SIDE_OUT)
                                sx, sy = x - u[1] * d, y + u[0] * d
                                below = [h for h in grid.vertical(sx, sy) if h <= z + 0.03]  # flush counts (deck at a coping)
                                if below and z - max(below) < MIN_DROP:
                                    good = False
                            for d in (0.0, -0.08, 0.08):
                                above = [h for h in grid.vertical(x - u[1] * d, y + u[0] * d)
                                         if z + 0.03 < h < z + CLEARANCE]
                                if above:
                                    good = False
                            ok.append((good, t, z))
                        # posts under a rail fail the side drop over a few samples: bridge failures <= 0.3 m
                        gap_max = max(1, int(0.3 / (L / steps)))
                        k = 0
                        while k < len(ok):
                            if ok[k][0]:
                                k += 1
                                continue
                            e = k
                            while e + 1 < len(ok) and not ok[e + 1][0]:
                                e += 1
                            if k > 0 and e + 1 < len(ok) and e - k + 1 <= gap_max:
                                for m in range(k, e + 1):
                                    ok[m] = (True, ok[m][1], ok[m][2])
                            k = e + 1
                        i = 0
                        while i < len(ok):
                            if not ok[i][0]:
                                i += 1
                                continue
                            j = i
                            while j + 1 < len(ok) and ok[j + 1][0]:
                                j += 1
                            (_, t0, z0), (_, t1, z1) = ok[i], ok[j]
                            if t1 - t0 >= MIN_RAIL:
                                rails.append(dict(src='%s p%d' % (n[len('ss_24_ground_structure_01'):] or '01', pi),
                                                  a=(ox + u[0] * t0, oy + u[1] * t0, z0),
                                                  b=(ox + u[0] * t1, oy + u[1] * t1, z1), w=width))
                            i = j + 1
    print('tube method:', len(rails), 'rails before dedupe;', skipped_slabs, 'slab components skipped')
    return rails


# ---------------------------------------------------------------------------------------------------------------
# v2: inventory, runtime lips, narrow tops, prop templates
# ---------------------------------------------------------------------------------------------------------------

def load_json(path, default):
    try:
        return json.load(open(path, encoding='utf-8'))
    except (OSError, ValueError):
        return default


def parse_ymaps():
    """Every entity record in the park's ymaps: dicts (ymap, off, n64, joaat, flags, pos, quat, scale)."""
    out = []
    for f in sorted(os.listdir(META)):
        d = open(os.path.join(META, f), 'rb').read()
        for r in range(0x10, len(d) - 0x60, 8):
            q = struct.unpack_from('<4f', d, r - 0x10)
            if abs(sum(c * c for c in q) - 1) > 1e-3:
                continue
            p = struct.unpack_from('<3f', d, r + 0x18)
            if not all(math.isfinite(c) and abs(c) < 20000 for c in p):
                continue
            sxy, sz = struct.unpack_from('<2f', d, r + 0x34)
            if not (0.05 < sxy < 20 and 0.05 < sz < 20):
                continue
            out.append(dict(ymap=f, off=r, n64=struct.unpack_from('<Q', d, r)[0],
                            joaat=struct.unpack_from('<I', d, r + 0x24)[0],
                            flags=struct.unpack_from('<I', d, r + 0x28)[0], pos=p, quat=q, scale=(sxy, sz)))
    return out


def resolve_names(keys):
    cache = load_json(NAMES_CACHE, {})
    for k in keys:
        h = '0x%016X' % k
        if h in cache:
            continue
        r = subprocess.run([VICERPF, 'whatis', h], capture_output=True, text=True)
        first = (r.stdout.strip().splitlines() or [''])[0].split()
        cache[h] = first[0] if first and r.returncode == 0 and 'name64' in r.stdout else None
    json.dump(cache, open(NAMES_CACHE, 'w', encoding='utf-8'), indent=0, sort_keys=True)
    return {int(h, 16): n for h, n in cache.items()}


def find_drawable(name):
    """Archive path (relative to game/) of the archetype's drawable (.zdr) or fragment (.zft), cached."""
    cache = load_json(DRAWABLE_CACHE, {})
    if name not in cache:
        found = None
        for ext in ('.zdr', '.zft'):
            r = subprocess.run([VICERPF, 'find', P.GAME, name + ext], capture_output=True,
                               text=True)
            hits = [h for h in r.stdout.split() if 'core_bvh4' not in h and h.endswith('/' + name + ext)]
            if hits:
                found = hits[0]
                break
        cache[name] = found
        json.dump(cache, open(DRAWABLE_CACHE, 'w', encoding='utf-8'), indent=0, sort_keys=True)
    return cache[name]


def drawable_glb(archive_path):
    p = os.path.join(GLB_DIR, *archive_path.split('/')) + '.glb'
    if not os.path.exists(p):
        subprocess.run([VICERPF, 'convert', P.GAME + '/' + archive_path, '-o', GLB_DIR], cwd=ROOT, capture_output=True)
    return p if os.path.exists(p) else None


def local_mesh(glb):
    """Triangles of mesh 0 in the drawable's own space (game axes)."""
    j, b = load_glb(glb)
    tris = []
    for pr in j['meshes'][0]['primitives']:
        loc = [(g[0], -g[2], g[1]) for g in accessor(j, b, pr['attributes']['POSITION'])]
        idx = [t[0] for t in accessor(j, b, pr['indices'])]
        tris += [(loc[idx[k]], loc[idx[k + 1]], loc[idx[k + 2]]) for k in range(0, len(idx) - 2, 3)]
    return tris


def census(tris, tag):
    """The runtime's rails over `tris` (skate_rail_census): list of polylines."""
    os.makedirs(WORK, exist_ok=True)
    path = os.path.join(WORK, tag + '.bin')
    with open(path, 'wb') as f:
        for t in tris:
            f.write(struct.pack('<9fI', *t[0], *t[1], *t[2], 0))
    r = subprocess.run([CENSUS, path], capture_output=True, text=True, check=True)
    rails = [[tuple(map(float, p.split(','))) for p in line.split()[1:]] for line in r.stdout.splitlines()
             if line.startswith('RAIL ')]
    head = [line for line in r.stdout.splitlines() if line.startswith('census')]
    return rails, (head[0] if head else '')


def seg_dist(p, a, b):
    """(plan distance, dz, point on segment) from p to segment a-b."""
    d = [b[i] - a[i] for i in range(3)]
    L2 = sum(x * x for x in d) or 1e-12
    t = max(0.0, min(1.0, sum((p[i] - a[i]) * d[i] for i in range(3)) / L2))
    c = [a[i] + d[i] * t for i in range(3)]
    return math.hypot(p[0] - c[0], p[1] - c[1]), p[2] - c[2], c


def narrow_tops(lips, src):
    """Centre lines of lip pairs 2-32 cm apart at one height: [dict(src, a, b, w)] (straight pieces >= MIN_RAIL)."""
    segs = [(i, r[k], r[k + 1]) for i, r in enumerate(lips) for k in range(len(r) - 1)]
    grid = {}
    for s in segs:
        lo = [min(s[1][c], s[2][c]) - PAIR_MAX for c in range(2)]
        hi = [max(s[1][c], s[2][c]) + PAIR_MAX for c in range(2)]
        for cx in range(math.floor(lo[0]), math.floor(hi[0]) + 1):
            for cy in range(math.floor(lo[1]), math.floor(hi[1]) + 1):
                grid.setdefault((cx, cy), []).append(s)
    out = []
    for i, r in enumerate(lips):
        pts = []
        for k in range(len(r) - 1):
            n = max(1, int(math.dist(r[k], r[k + 1]) / 0.05))
            pts += [tuple(r[k][c] + (r[k + 1][c] - r[k][c]) * s / n for c in range(3)) for s in range(n)]
        pts.append(tuple(r[-1]))
        centre = []  # (point, width) or None
        for p in pts:
            best = None
            for s in grid.get((math.floor(p[0]), math.floor(p[1])), ()):
                if s[0] == i:
                    continue
                pd, dz, c = seg_dist(p, s[1], s[2])
                if PAIR_MIN <= pd <= PAIR_MAX and abs(dz) < PAIR_DZ and (best is None or pd < best[0]):
                    best = (pd, c)
            centre.append(None if best is None else
                          (tuple((p[c] + best[1][c]) * 0.5 for c in range(3)), best[0]))
        # runs of paired samples (gaps <= 0.3 m bridged), straight pieces by Douglas-Peucker (2 cm)
        k = 0
        while k < len(centre):
            if centre[k] is None:
                k += 1
                continue
            run = [centre[k]]
            gap = 0
            m = k + 1
            while m < len(centre) and gap * 0.05 <= 0.3:
                if centre[m] is None:
                    gap += 1
                else:
                    gap = 0
                    run.append(centre[m])
                m += 1
            k = m
            pts3 = [c[0] for c in run]
            for (ia, ib) in dp3(pts3, 0, len(pts3) - 1, 0.02):
                a, b = pts3[ia], pts3[ib]
                L = math.dist(a, b)
                hl = math.hypot(b[0] - a[0], b[1] - a[1])
                if L >= MIN_RAIL and abs(b[2] - a[2]) <= MAX_SLOPE * max(hl, 1e-6):
                    w = sum(c[1] for c in run[ia:ib + 1]) / (ib - ia + 1)
                    out.append(dict(src=src, a=a, b=b, w=w))
    return out


def dp3(pts, i, j, tol):
    if j - i < 2:
        return [(i, j)]
    worst, wi = 0.0, -1
    for k in range(i + 1, j):
        pd, dz, _ = seg_dist(pts[k], pts[i], pts[j])
        d = math.hypot(pd, dz)
        if d > worst:
            worst, wi = d, k
    if worst <= tol:
        return [(i, j)]
    return dp3(pts, i, wi, tol) + dp3(pts, wi, j, tol)


def dedupe(rails, kept=None, radius=0.06):
    """Longest first; a rail keeps its stretches (>= MIN_RAIL) farther than `radius` from every kept rail."""
    kept = list(kept or [])

    def near(p):
        for k in kept:
            if math.dist(p, seg_dist(p, k['a'], k['b'])[2]) < radius:
                return True
        return False
    for r in sorted(rails, key=lambda r: -math.dist(r['a'], r['b'])):
        a, b = r['a'], r['b']
        n = max(1, int(math.dist(a, b) / 0.05))
        pts = [tuple(a[c] + (b[c] - a[c]) * s / n for c in range(3)) for s in range(n + 1)]
        free = [not near(p) for p in pts]
        i = 0
        while i <= n:
            if not free[i]:
                i += 1
                continue
            j = i
            while j < n and free[j + 1]:
                j += 1
            if math.dist(pts[i], pts[j]) >= MIN_RAIL:
                kept.append(dict(r, a=pts[i], b=pts[j]))
            i = j + 1
    return kept


def under_another(r, rails):
    """True when another rail runs within 0.15 m (plan) and 0.03..0.46 m above r's middle (a railing's lower bar)."""
    m = tuple((r['a'][c] + r['b'][c]) * 0.5 for c in range(3))
    for o in rails:
        if o is r:
            continue
        pd, dz, _ = seg_dist(m, o['a'], o['b'])
        if pd < 0.15 and -CLEARANCE < dz < -0.03:
            return True
    return False


def quaternion_check(ents, names, grid):
    """Benches stand on the park's ground: count foot vertices on the ground mesh with q and with conj(q)."""
    path = find_drawable('prop_am_bench_22a')
    glb = drawable_glb(path) if path else None
    if not glb:
        return dict(result='not run (no bench drawable)')
    loc = [v for t in local_mesh(glb) for v in t]
    zmin = min(v[2] for v in loc)
    feet = list({v for v in loc if v[2] < zmin + 0.05})
    rows, seen = [], set()
    votes = {'q': 0, 'conj': 0}
    for e in ents:
        if names.get(e['n64']) != 'prop_am_bench_22a':
            continue
        key = tuple(round(c, 2) for c in e['pos'])
        if key in seen:
            continue
        seen.add(key)
        res = {}
        for lab, q in (('q', e['quat']), ('conj', qconj(e['quat']))):
            ok = 0
            for v in feet:
                w = qrot(q, v)
                x, y, z = w[0] + e['pos'][0], w[1] + e['pos'][1], w[2] + e['pos'][2]
                hs = [h for h in grid.vertical(x, y) if h < z + 0.3]
                ok += 1 if hs and abs(max(hs) - z) < 0.06 else 0
            res[lab] = ok
        full = {k: v == len(feet) for k, v in res.items()}
        for k in votes:
            votes[k] += 1 if full[k] else 0
        rows.append(dict(pos=[round(c, 3) for c in e['pos']], yaw_deg=round(2 * math.degrees(math.atan2(
            e['quat'][2], e['quat'][3])), 1), feet=len(feet), on_ground_q=res['q'], on_ground_conj=res['conj']))
    result = ('conjugate (ymap stores the inverse rotation)' if votes['conj'] > votes['q'] else
              'as stored' if votes['q'] > votes['conj'] else 'undecided')
    return dict(result=result, benches=len(rows), all_feet_on_ground=votes, rows=rows)


def map_search():
    out = {}
    for pat in MAP_PATTERNS:
        r = subprocess.run([VICERPF, 'find', P.GAME, pat], capture_output=True, text=True)
        names = sorted({h.rsplit('/', 1)[-1].rsplit('.', 1)[0] for h in r.stdout.split()
                        if 'core_bvh4' not in h and (h.endswith('.zdr') or h.endswith('.zft'))})
        out[pat] = dict(count=len(names), names=names[:40])
    return out


def in_park(p):
    return PARK_BOUNDS[0] < p[0] < PARK_BOUNDS[1] and PARK_BOUNDS[2] < p[1] < PARK_BOUNDS[3]


def place(e, a):
    q = qconj(e['quat'])
    s = (e['scale'][0], e['scale'][0], e['scale'][1])
    w = qrot(q, (a[0] * s[0], a[1] * s[1], a[2] * s[2]))
    return tuple(w[c] + e['pos'][c] for c in range(3))


SS_META_RPF = 'levels.rpf/levels/americas/map/environment/island_01/city/suburbs_south/ss_metadata.rpf'


def ensure_meta():
    """vise-skate repo: copy the park's ymaps (every ss_24_* entry of ss_metadata.rpf) into META, flat, once."""
    if os.path.isdir(META) and os.listdir(META):
        return
    import shutil
    tmp = META + '.tmp'
    shutil.rmtree(tmp, ignore_errors=True)
    subprocess.run([VICERPF, 'extract', P.game(SS_META_RPF), '-p', 'ss_24_*', '-o', tmp], check=True,
                   capture_output=True)
    os.makedirs(META, exist_ok=True)
    for dp, _dn, fn in os.walk(tmp):
        for f in fn:
            shutil.copyfile(os.path.join(dp, f), os.path.join(META, f))
    shutil.rmtree(tmp, ignore_errors=True)
    print('ymaps:', len(os.listdir(META)), 'ss_24_* entries of', SS_META_RPF)


def main():
    t0 = time.time()
    ensure_meta()
    if not os.path.exists(CENSUS):
        sys.exit('skate_rail_census.exe not found (%s): setup.ps1 builds it (tools/gen/skate_rail_census, cargo)' % CENSUS)
    rng = random.Random(1)

    # 1. inventory of the park's ymaps
    ents = parse_ymaps()
    names = resolve_names(sorted({e['n64'] for e in ents}))
    print(len(ents), 'entity records in', len(os.listdir(META)), 'ymaps;', sum(1 for e in ents if in_park(e['pos'])),
          'in the park bounds', PARK_BOUNDS)

    # 2. park structures (world) -> runtime lips -> narrow tops
    sents = find_entities()
    for n in NAMES:
        print('%-36s %s' % (n, [(tuple(round(c, 3) for c in p), tuple(round(c, 3) for c in q), f)
                                 for p, q, f in sents.get(n, [])]))
    prims = load_world(sents)
    alltris = [tuple(v[i] for i in t) for (_, _, v, ts) in prims for t in ts]
    grid = TriGrid(alltris)
    print(len(prims), 'primitives,', len(alltris), 'triangles (park structures, world space)')
    lips, head = census(alltris, 'park_structures')
    print('runtime rail census of the park meshes:', head, '->', len(lips), 'lips')
    lip_rails = narrow_tops(lips, 'lip')
    kept = dedupe(lip_rails)
    print('narrow tops (lip pairs 2-32 cm apart):', len(lip_rails), 'pieces ->', len(kept), 'after dedupe')
    for r in kept:
        r['kind'] = 0

    # 3. v1 tubes the lip pass missed
    tubes = tube_rails(prims, grid, rng)
    before = len(kept)
    kept = dedupe(tubes, kept)
    added = kept[before:]
    for r in added:
        r['kind'] = 1
    lower = [r for r in added if under_another(r, kept)]
    kept = [r for r in kept if not (r.get('kind') == 1 and r in lower)]
    print('v1 tubes:', len(tubes), 'pieces,', len(added), 'not covered by lips,', len(lower),
          'dropped (a rail within 0.46 m above: lower railing bars) ->', len(kept), 'structure rails')

    # 4. quaternion convention
    qc = quaternion_check(ents, names, grid)
    print('quaternion check:', qc.get('result'), qc.get('all_feet_on_ground'), 'over', qc.get('benches'), 'benches')
    for row in qc.get('rows', []):
        print('   bench', row)

    # 5. prop templates
    archetypes = {}
    for e in ents:
        n = names.get(e['n64'])
        if not n or not in_park(e['pos']):
            continue
        a = archetypes.setdefault(n, dict(count=0, ymaps=set(), name64='0x%016X' % e['n64'], joaat='0x%08X' % e['joaat']))
        a['count'] += 1
        a['ymaps'].add(e['ymap'])
    templates = {}
    for n in sorted(archetypes):
        a = archetypes[n]
        a['ymaps'] = sorted(a['ymaps'])
        a['structure'] = n in NAMES
        a['grindable_name'] = bool(GRINDABLE.search(n)) and not n.endswith('_dtl') and n not in NAMES
        if not a['grindable_name']:
            continue
        path = find_drawable(n)
        a['drawable'] = path
        glb = drawable_glb(path) if path else None
        if not glb:
            print('template %-36s no drawable converted (%s)' % (n, path))
            continue
        tris = local_mesh(glb)
        zmin = min(v[2] for t in tris for v in t)
        zmax = max(v[2] for t in tris for v in t)
        a['bbox_local'] = [[round(min(v[c] for t in tris for v in t), 3) for c in range(3)],
                           [round(max(v[c] for t in tris for v in t), 3) for c in range(3)]]
        plips, phead = census(tris, 'tpl_' + n)
        pr = [r for r in dedupe(narrow_tops(plips, n)) if min(r['a'][2], r['b'][2]) >= zmin + PROP_MIN_HEIGHT]
        a['template_rails'] = len(pr)
        print('template %-36s %5d tris, %3d lips, %2d rails (height %.2f m) %s' % (n, len(tris), len(plips), len(pr),
                                                                                zmax - zmin, phead))
        if pr:
            templates[n] = dict(model=int(a['name64'], 16), joaat=int(a['joaat'], 16), rails=pr, zmin=zmin)

    # 6. static placements of the templates
    statics = []
    prop_rails = []
    for e in ents:
        n = names.get(e['n64'])
        if n not in templates or not in_park(e['pos']):
            continue
        key = (n, tuple(round(c, 2) for c in e['pos']))
        if any(s['key'] == key for s in statics):
            continue
        statics.append(dict(key=key, name=n, model=templates[n]['model'], pos=e['pos'], quat=e['quat'],
                            scale=e['scale'], ymap=e['ymap']))
        for k, r in enumerate(templates[n]['rails']):
            prop_rails.append(dict(src='%s#%d' % (n, len(statics) - 1), a=place(e, r['a']), b=place(e, r['b']),
                                   w=r['w'], kind=2))
    print(len(statics), 'static prop placements with a template ->', len(prop_rails), 'prop rails')
    allr = kept + prop_rails
    allr.sort(key=lambda r: (r['kind'], r['a'][0], r['a'][1]))
    for r in allr:
        print('%d %-30s (%.2f, %.2f, %.2f) -> (%.2f, %.2f, %.2f) len %.2f w %.3f' % (
            r['kind'], r['src'], *r['a'], *r['b'], math.dist(r['a'], r['b']), r['w']))
    print(len(allr), 'rails: %d lip, %d tube, %d prop' % tuple(sum(1 for r in allr if r['kind'] == k) for k in range(3)))

    write_header(allr, templates, statics)
    write_bin(allr, templates, statics)
    write_inventory(ents, names, archetypes, templates, statics, qc, allr)
    print('done in %.0f s' % (time.time() - t0))


def write_header(allr, templates, statics):
    L = [
        '// GENERATED by tools/gen/gen_skate_park_rails.py v2 (2026-12-08). Do not edit.',
        '// ss_24 skate park grind rails (world metres): kind 0 = narrow top found by the SkateV runtime\'s own rail',
        '// finder over the park\'s visual meshes (lip pairs 2-32 cm apart), 1 = v1 tube method, 2 = rail of a static',
        '// prop placement (template below, ymap quaternion conjugated). Templates: rails in a prop\'s own space, for',
        '// objects found in game by model (name64). PORT.md sections 18 and 22; inventory generated/data/park_assets.json.',
        '#pragma once',
        '',
        '#include <cstdint>',
        '',
        'namespace rails_data {',
        '',
        'struct ParkRail {',
        '    float ax, ay, az, bx, by, bz;  // top line ends',
        '    float width;                   // bar width in plan (m)',
        '    const char* src;               // lip / drawable suffix + primitive / prop#placement',
        '    uint8_t kind;                  // 0 lip pair, 1 tube (v1), 2 static prop',
        '};',
        '',
        'inline constexpr ParkRail kParkRails[] = {',
    ]
    for r in allr:
        L.append('    {%.3ff, %.3ff, %.3ff, %.3ff, %.3ff, %.3ff, %.3ff, "%s", %d},' % (*r['a'], *r['b'], r['w'],
                                                                                      r['src'], r['kind']))
    L += ['};', '', 'inline constexpr unsigned kParkRailCount = sizeof(kParkRails) / sizeof(kParkRails[0]);', '',
          'struct TemplateRail {', '    float ax, ay, az, bx, by, bz, width;  // prop space (m)', '};', '',
          'struct RailTemplate {', '    uint64_t model;     // name64 (GET_ENTITY_MODEL)', '    uint32_t joaat;',
          '    const char* name;', '    uint16_t first, count;  // into kTemplateRails', '};', '']
    trs, tpl = [], []
    for n in sorted(templates):
        t = templates[n]
        tpl.append((t['model'], t['joaat'], n, len(trs), len(t['rails'])))
        trs += t['rails']
    L.append('inline constexpr TemplateRail kTemplateRails[] = {')
    for r in trs:
        L.append('    {%.3ff, %.3ff, %.3ff, %.3ff, %.3ff, %.3ff, %.3ff},' % (*r['a'], *r['b'], r['w']))
    if not trs:
        L.append('    {0, 0, 0, 0, 0, 0, 0},')
    L += ['};', '', 'inline constexpr RailTemplate kRailTemplates[] = {']
    for m, j, n, f, c in tpl:
        L.append('    {0x%016XULL, 0x%08Xu, "%s", %d, %d},' % (m, j, n, f, c))
    if not tpl:
        L.append('    {0, 0, "", 0, 0},')
    L += ['};', 'inline constexpr unsigned kRailTemplateCount = %d;' % len(tpl), '',
          '// Static placements already in kParkRails (kind 2): the live object scan skips objects within 0.5 m of one',
          '// (and logs its live transform against the ymap one).',
          'struct StaticProp {', '    uint64_t model;', '    float x, y, z;', '    float qx, qy, qz, qw;  // world rotation (ymap conjugated)',
          '};', '', 'inline constexpr StaticProp kStaticProps[] = {']
    for s in statics:
        q = qconj(s['quat'])
        L.append('    {0x%016XULL, %.3ff, %.3ff, %.3ff, %.5ff, %.5ff, %.5ff, %.5ff},' % (s['model'], *s['pos'], *q))
    if not statics:
        L.append('    {0, 0, 0, 0, 0, 0, 0, 1},')
    L += ['};', 'inline constexpr unsigned kStaticPropCount = %d;' % len(statics), '', '}  // namespace rails_data', '']
    open(OUT, 'w', newline='\n').write('\n'.join(L))
    print('wrote', OUT)


def write_bin(allr, templates, statics):
    """2026-12-09 runtime-data: park_rails.bin (layout in the module doc), the values write_header prints."""
    w = DF.Writer()
    for r in allr:
        for v in (*r['a'], *r['b'], r['w']):
            w.f32('%.3f' % v)
        w.str(r['src'])
        w.u8(r['kind'])
    trs, tpl = [], []
    for n in sorted(templates):
        t = templates[n]
        tpl.append((t['model'], t['joaat'], n, len(trs), len(t['rails'])))
        trs += t['rails']
    w.u32(len(trs))
    for r in trs:
        for v in (*r['a'], *r['b'], r['w']):
            w.f32('%.3f' % v)
    w.u32(len(tpl))
    for m, j, n, f, c in tpl:
        w.u64(m)
        w.u32(j)
        w.str(n)
        w.u16(f)
        w.u16(c)
    w.u32(len(statics))
    for st in statics:
        w.u64(st['model'])
        for v in st['pos']:
            w.f32('%.3f' % v)
        for v in qconj(st['quat']):
            w.f32('%.5f' % v)
    n = DF.write_file(OUT_BIN, b'SKPR', len(allr), w.b, P.GAME_EXE)
    print('wrote', OUT_BIN, '(%d bytes)' % n)


def write_inventory(ents, names, archetypes, templates, statics, qc, allr):
    os.makedirs(os.path.dirname(INVENTORY), exist_ok=True)
    zbn = []
    r = subprocess.run([VICERPF, 'find', P.GAME, '*ss_24_*.zbn'], capture_output=True, text=True)
    zbn = sorted(h.rsplit('/', 1)[-1] for h in r.stdout.split())
    park = []
    for e in ents:
        if not in_park(e['pos']):
            continue
        n = names.get(e['n64'])
        park.append(dict(name=n, name64='0x%016X' % e['n64'], joaat='0x%08X' % e['joaat'], ymap=e['ymap'],
                         offset='0x%X' % e['off'], flags='0x%08X' % e['flags'],
                         pos=[round(c, 3) for c in e['pos']], quat_ymap=[round(c, 5) for c in e['quat']],
                         scale=[round(c, 3) for c in e['scale']],
                         kind='structure' if n in NAMES else 'template' if n in templates else
                         'grindable-name' if n and GRINDABLE.search(n) else 'other' if n else 'unresolved'))
    inv = dict(
        generated='2026-12-08 by tools/gen/gen_skate_park_rails.py v2',
        game='GTA VI Xbox Series 1.0.2.1',
        park_bounds=dict(x=PARK_BOUNDS[:2], y=PARK_BOUNDS[2:]),
        ymaps=dict(folder='levels.rpf/levels/americas/map/environment/island_01/city/suburbs_south/ss_metadata.rpf',
                   copies='extracted/_analysis/skatepark/ss_24_meta', files=len(os.listdir(META)),
                   entity_records=len(ents), in_park=len(park),
                   record_layout='stride 0x90; from name64 R: quat xyzw R-0x10 (inverse rotation), name64 R, pos '
                                 'R+0x18, joaat R+0x24, flags R+0x28, scale xy/z R+0x34/R+0x38'),
        structures={n: dict(drawable=MERGED[5:] + '/' + n + '.zdr') for n in NAMES},
        collision=dict(files=zbn, decoded=False,
                       note='static bounds of the ss_24 map block (vicerpf does not convert bounds); in game the '
                            'v1 stair / flat-bar rails were in GTA collision within 0-2.6 cm of the visual top'),
        quaternion_check=qc,
        archetypes_in_park={n: dict(a, template_rails=len(templates[n]['rails']) if n in templates else 0)
                            for n, a in sorted(archetypes.items())},
        static_template_placements=[dict(name=s['name'], pos=[round(c, 3) for c in s['pos']],
                                         quat_ymap=[round(c, 5) for c in s['quat']], ymap=s['ymap']) for s in statics],
        rails=dict(total=len(allr), lip=sum(1 for r in allr if r['kind'] == 0),
                   tube=sum(1 for r in allr if r['kind'] == 1), prop=sum(1 for r in allr if r['kind'] == 2)),
        map_search=map_search(),
        entities=sorted(park, key=lambda e: (e['kind'] != 'structure', e['name'] or '', e['pos'])),
    )
    json.dump(inv, open(INVENTORY, 'w', encoding='utf-8'), indent=1)
    print('wrote', INVENTORY, '(%d park entities, %d archetypes)' % (len(park), len(archetypes)))


if __name__ == '__main__':
    sys.exit(main())
