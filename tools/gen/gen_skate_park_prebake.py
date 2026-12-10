"""Offline pre-bake of the ss_24 skate park from GTA VI's static collision (2026-12-08).

RETIRED 2026-12-09 (vise-skate repo): the park cells overrode the exact world cache (a park ramp floated), so
setup.ps1 no longer runs this and vise-skate.ini has bake_prebake=0. Kept because gen_skate_world_cache.py uses
its simplify(); it can still be run by hand (output: generated/prebake).

Writes bake-format-v2 cell files (vise-skate world_bake.cpp, PORT.md sections 21 / 23 / 26) built from the decoded
static bounds (tools/gen/zbn.py) instead of in-game LOS probing:
  - generated/prebake/<cx>_<cy>.bin   (installed to bin\\plugins\\skate\\bake\\prebake\\ by
    install.ps1; read-only source: a user bake of the same cell wins, see below)
  - extracted/_analysis/skatepark/bounds/park_prebake.obj / park_prebake_topdown.png / park_collision_topdown.png
  - extracted/_analysis/skatepark/bounds/gen_skate_park_prebake.log (this run's output) and rails_vs_collision.log

Source [static + validated in game, zbn_validate.py]:
  - The MOVER set only: ss_merged.rpf/ss_24_*.zbn (not hi@ss_24_*). In-game LOS ground probes (fine lattice, bake
    grids) and the skater's ground contacts match it (median |dz| 0-3.5 mm); the hi@ set (type flags 0x2) holds thin
    rails / props the LOS probes (flags 1) do not hit, and the rail table already covers its rails within 2.7 cm.
  - Region: the park x -1011..-949, y 53..164 plus a 6 m margin; triangles whose lowest vertex is above 7.0 m (the
    freeway deck over the park) are left out; downward faces of tessellated primitives are left out.

Cell file (one High layer, no base triangles):
  header SKBK v2 (game build 1.0.2.1, plugin "prebake <ver>"), mask 0, 0 base triangles, 1 layer:
  rect = region clipped to the cell, coverage 1 m squares (1 = a decoded upward surface below 7 m at the square's
  centre; 0 = live sampling stays on there), detail High, time = PREBAKE_TIME, model = 'PREBAKE' tag, triangles
  (SvHostTri: 3 x vec3 + material 0) with kinds 0 ground (normal z >= 0.3) / 2 wall.
  The plugin (0.8.4-exp) loads bake\\prebake\\<cell>.bin under any user bake of that cell: user layers and the user
  base win wherever they cover; the prebake fills the rest.

Simplification: coplanar triangle regions (normal within 0.26 deg, vertices within 2 mm of the seed plane, edge-
connected) whose boundary is a single simple loop are re-triangulated from their boundary with collinear points
removed (ear clipping, area checked); regions with holes / non-manifold borders keep their triangles. Sharp edges are
kept by construction (only coplanar neighbours merge). Bowls / ramps keep the collision mesh as authored.
Rails: left to the plugin (table rails + clearance at push time clip any baked triangle in a rail volume).

Run: python -I tools/gen/gen_skate_park_prebake.py   (extracts the .zbn files with vicerpf if missing)
"""
import glob
import math
import os
import re
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import zbn  # noqa: E402
import zbn_validate  # noqa: E402

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import skate_paths as P  # noqa: E402  (game dump, vicerpf, generated/ paths: setup.ps1)
ROOT = P.WORKROOT  # extraction caches live under generated/work
VICERPF = P.VICERPF
MERGED = P.GAME + '/levels.rpf/levels/americas/map/environment/island_01/city/suburbs_south/ss_merged.rpf'
OUT_AN = os.path.join(ROOT, 'extracted', '_analysis', 'skatepark', 'bounds')
RAW = zbn_validate.RAW
OUT_BIN = P.PREBAKE
RAILS_HPP = os.path.join(P.INCLUDE, 'park_rails_data.hpp')

PARK = (-1011.0, 53.0, -949.0, 164.0)
MARGIN = 6.0
REGION = (PARK[0] - MARGIN, PARK[1] - MARGIN, PARK[2] + MARGIN, PARK[3] + MARGIN)
ZCUT = 7.0
CELL = 64.0
COV = 1.0
PREBAKE_TIME = 1796774400   # 2026-12-08 00:00 UTC (older than any user bake: priority is moot, see the loader)
MODEL_TAG = 0x454B4142455250  # 'PREBAKE' little-endian
PLUGIN_TAG = b'prebake 0.8.4'
IMAGE_SIZE, TIMESTAMP = 0x0B06D000, 1794606036

LOG = []


def log(*a):
    s = ' '.join(str(x) for x in a)
    print(s)
    LOG.append(s)


def ensure_raw():
    if len(glob.glob(os.path.join(RAW, 'ss_24_*.zbn'))) >= 14:
        return
    subprocess.run([VICERPF, 'extract', MERGED, '-o', os.path.join(OUT_AN, 'raw'), '-p', '*ss_24_*.zbn'], cwd=ROOT,
                   check=True)


def tri_normal(a, b, c):
    n = zbn._cross(zbn._sub(b, a), zbn._sub(c, a))
    L = math.sqrt(zbn._dot(n, n))
    return (n[0] / L, n[1] / L, n[2] / L, L * 0.5) if L > 1e-12 else None


# ---- coplanar simplification ----
def simplify(tris):
    """tris: list of (a, b, c). Returns the new list and counts."""
    key = lambda p: (round(p[0] * 1000), round(p[1] * 1000), round(p[2] * 1000))
    vid, verts = {}, []
    T = []
    for a, b, c in tris:
        ids = []
        for p in (a, b, c):
            k = key(p)
            if k not in vid:
                vid[k] = len(verts)
                verts.append(p)
            ids.append(vid[k])
        if len(set(ids)) == 3:
            T.append(tuple(ids))
    N = []
    for t in T:
        n = tri_normal(verts[t[0]], verts[t[1]], verts[t[2]])
        N.append(n)
    edges = {}
    for i, t in enumerate(T):
        for k in range(3):
            e = (t[k], t[(k + 1) % 3])
            edges.setdefault((min(e), max(e)), []).append(i)
    region = [-1] * len(T)
    out, merged_regions, kept_regions = [], 0, 0
    for s in range(len(T)):
        if region[s] != -1 or N[s] is None:
            continue
        n0 = N[s]
        d0 = zbn._dot(n0[:3], verts[T[s][0]])
        reg, stack = [s], [s]
        region[s] = s
        while stack:
            i = stack.pop()
            t = T[i]
            for k in range(3):
                e = (min(t[k], t[(k + 1) % 3]), max(t[k], t[(k + 1) % 3]))
                for j in edges[e]:
                    if region[j] != -1 or N[j] is None:
                        continue
                    if zbn._dot(N[j][:3], n0[:3]) < 0.99999:
                        continue
                    if any(abs(zbn._dot(n0[:3], verts[v]) - d0) > 0.002 for v in T[j]):
                        continue
                    region[j] = s
                    reg.append(j)
                    stack.append(j)
        if len(reg) < 3:
            out += [T[i] for i in reg]
            continue
        new = retri(reg, T, verts, n0)
        if new is None:
            kept_regions += 1
            out += [T[i] for i in reg]
        else:
            merged_regions += 1
            out += new
    for i in range(len(T)):
        if N[i] is None:
            pass  # degenerate: dropped
    res = [(verts[a], verts[b], verts[c]) for a, b, c in out]
    return res, merged_regions, kept_regions


def retri(reg, T, verts, n0):
    rs = set(reg)
    directed = set()
    for i in reg:
        t = T[i]
        for k in range(3):
            directed.add((t[k], t[(k + 1) % 3]))
    nxt = {}
    for a, b in directed:
        if (b, a) not in directed:
            if a in nxt:
                return None  # non-manifold boundary vertex
            nxt[a] = b
    if not nxt:
        return None
    # canonical start (2026-12-09): the smallest boundary vertex id, not the first key of `nxt` (whose order is CPython
    # set iteration order of int tuples): the triangulation, the collinear pass and the area sums all follow the loop's
    # start, and the Rust port (tools/vise-skate-gen) must reproduce it byte for byte
    start = min(nxt)
    loop, v = [start], nxt[start]
    while v != start:
        loop.append(v)
        if len(loop) > len(nxt) or v not in nxt:
            return None
        v = nxt[v]
    if len(loop) != len(nxt):
        return None  # more than one loop (holes)
    # 2D frame on the plane
    n = n0[:3]
    u = zbn._norm(zbn._cross(n, (0.0, 0.0, 1.0) if abs(n[2]) < 0.9 else (1.0, 0.0, 0.0)))
    w = zbn._cross(n, u)
    P = {i: (zbn._dot(verts[i], u), zbn._dot(verts[i], w)) for i in loop}
    # drop collinear points
    changed = True
    while changed and len(loop) > 3:
        changed = False
        for k in range(len(loop)):
            a, b, c = P[loop[k - 1]], P[loop[k]], P[loop[(k + 1) % len(loop)]]
            ab = (b[0] - a[0], b[1] - a[1])
            bc = (c[0] - b[0], c[1] - b[1])
            cr = ab[0] * bc[1] - ab[1] * bc[0]
            la, lb = math.hypot(*ab), math.hypot(*bc)
            if la < 1e-9 or lb < 1e-9 or (abs(cr) < 1e-5 * la * lb and ab[0] * bc[0] + ab[1] * bc[1] > 0):
                del loop[k]
                changed = True
                break
    area_old = sum(tri_normal(verts[T[i][0]], verts[T[i][1]], verts[T[i][2]])[3] for i in reg)
    # polygon orientation in (u, w): CCW when the loop follows the triangles' winding around n
    sa = 0.0
    for k in range(len(loop)):
        a, b = P[loop[k]], P[loop[(k + 1) % len(loop)]]
        sa += a[0] * b[1] - b[0] * a[1]
    if sa <= 0 or abs(sa * 0.5 - area_old) > max(1e-4, 1e-3 * area_old):
        return None
    tris = ear_clip(loop, P)
    if tris is None or len(tris) >= len(reg):
        return None
    area_new = sum(tri_normal(verts[a], verts[b], verts[c])[3] for a, b, c in tris
                   if tri_normal(verts[a], verts[b], verts[c]))
    if abs(area_new - area_old) > max(1e-4, 1e-3 * area_old):
        return None
    return tris


def ear_clip(loop, P):
    idx = list(loop)
    out = []

    def cross(o, a, b):
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])
    guard = 0
    while len(idx) > 3:
        guard += 1
        if guard > 20000:
            return None
        found = False
        for k in range(len(idx)):
            i0, i1, i2 = idx[k - 1], idx[k], idx[(k + 1) % len(idx)]
            a, b, c = P[i0], P[i1], P[i2]
            if cross(a, b, c) <= 1e-12:
                continue
            ok = True
            for j in idx:
                if j in (i0, i1, i2):
                    continue
                p = P[j]
                if cross(a, b, p) >= -1e-12 and cross(b, c, p) >= -1e-12 and cross(c, a, p) >= -1e-12:
                    ok = False
                    break
            if ok:
                out.append((i0, i1, i2))
                del idx[k]
                found = True
                break
        if not found:
            return None
    out.append(tuple(idx))
    return out


# ---- rails vs collision ----
def table_rails():
    rx = re.compile(r'\{(-?[\d.]+)f, (-?[\d.]+)f, (-?[\d.]+)f, (-?[\d.]+)f, (-?[\d.]+)f, (-?[\d.]+)f, ([\d.]+)f, '
                    r'"([^"]*)", (\d)\}')
    out = []
    txt = open(RAILS_HPP, encoding='utf-8').read()
    body = txt.split('kParkRails[] = {', 1)[1].split('};', 1)[0]
    for m in rx.finditer(body):
        v = [float(m.group(i)) for i in range(1, 8)]
        out.append({'a': tuple(v[0:3]), 'b': tuple(v[3:6]), 'w': v[6], 'src': m.group(8), 'kind': int(m.group(9))})
    return out


def seg_pt(p, a, b):
    ab = zbn._sub(b, a)
    L2 = zbn._dot(ab, ab)
    t = 0.0 if L2 < 1e-12 else max(0.0, min(1.0, zbn._dot(zbn._sub(p, a), ab) / L2))
    return zbn._add(a, zbn._mulv(ab, t))


def rails_vs_collision(mover, hi):
    rails = table_rails()
    tubes = []
    for parts, tag in ((mover, 'mover'), (hi, 'hi@')):
        for p in parts:
            for t, d in p.polys:
                if t not in (zbn.P_CAPSULE, zbn.P_CYLINDER) or d['r'] > 0.08:
                    continue
                a, b = p.verts[d['v'][0]], p.verts[d['v'][1]]
                L = math.dist(a, b)
                plan = math.hypot(b[0] - a[0], b[1] - a[1])
                if L < 0.3 or plan < 1e-6 or abs(b[2] - a[2]) / plan > 0.7:
                    continue
                if not (REGION[0] <= (a[0] + b[0]) / 2 <= REGION[2] and REGION[1] <= (a[1] + b[1]) / 2 <= REGION[3]):
                    continue
                top = lambda q: (q[0], q[1], q[2] + d['r'])
                tubes.append({'a': top(a), 'b': top(b), 'r': d['r'], 'set': tag, 'file': p.file,
                              'prim': zbn.PRIM_NAMES[t]})
    lines = ['rails_vs_collision: %d table rails, %d thin horizontal collision tubes (r <= 8 cm, >= 0.3 m, slope <= 0.7) '
             'in the region (%d mover, %d hi@)' % (len(rails), len(tubes), sum(1 for t in tubes if t['set'] == 'mover'),
                                                  sum(1 for t in tubes if t['set'] == 'hi@'))]

    def covered(pt, segs, tol_plan=0.05, tol_z=0.05):
        for s in segs:
            q = seg_pt(pt, s['a'], s['b'])
            if math.hypot(q[0] - pt[0], q[1] - pt[1]) <= tol_plan and abs(q[2] - pt[2]) <= tol_z:
                return s
        return None
    # table rails: fraction of length on a collision tube top
    by_kind = {}
    for r in rails:
        L = math.dist(r['a'], r['b'])
        n = max(2, int(L / 0.1))
        hit, sets = 0, set()
        for i in range(n + 1):
            pt = zbn._add(r['a'], zbn._mulv(zbn._sub(r['b'], r['a']), i / n))
            s = covered(pt, tubes)
            if s:
                hit += 1
                sets.add(s['set'])
        f = hit / (n + 1)
        k = by_kind.setdefault(r['kind'], [0, 0, 0, 0.0])
        k[0] += 1
        k[3] += L
        if f >= 0.8:
            k[1] += 1
        elif f > 0.0:
            k[2] += 1
    names = {0: 'lip pair', 1: 'tube', 2: 'prop'}
    for k, v in sorted(by_kind.items()):
        lines.append('  table kind %d (%s): %d rails, %.0f m: %d on a collision tube top for >= 80 %% of their length, %d '
                     'partly, %d not (narrow tops / ledges / props are not tubes)' % (k, names.get(k, '?'), v[0], v[3],
                                                                                      v[1], v[2], v[0] - v[1] - v[2]))
    # collision tubes: covered by the table?
    missing = []
    tl = [{'a': r['a'], 'b': r['b']} for r in rails]
    for t in tubes:
        L = math.dist(t['a'], t['b'])
        n = max(2, int(L / 0.1))
        hit = sum(1 for i in range(n + 1) if covered(zbn._add(t['a'], zbn._mulv(zbn._sub(t['b'], t['a']), i / n)), tl))
        if hit / (n + 1) < 0.5:
            missing.append((t, L, hit / (n + 1)))
    lines.append('  collision tubes NOT in the table (< 50 %% covered within 5 cm): %d (%.1f m); top 40 by length:' % (
        len(missing), sum(m[1] for m in missing)))
    for t, L, f in sorted(missing, key=lambda m: -m[1])[:40]:
        lines.append('    %s %s %s r %.3f L %.2f m: (%.2f, %.2f, %.2f)->(%.2f, %.2f, %.2f), table covers %.0f %%' % (
            t['set'], t['file'], t['prim'], t['r'], L, *t['a'], *t['b'], f * 100))
    # candidates for rails\custom.json (mover tubes in the park proper, >= 0.6 m, disabled: the user opts in)
    cand = []
    for t, L, f in sorted(missing, key=lambda m: -m[1]):
        mx, my = (t['a'][0] + t['b'][0]) / 2, (t['a'][1] + t['b'][1]) / 2
        if t['set'] != 'mover' or L < 0.6 or not (PARK[0] <= mx <= PARK[2] and PARK[1] <= my <= PARK[3]):
            continue
        cand.append({'name': 'zbn_%s_%d' % (t['prim'], len(cand)), 'enabled': False, 'interp': 'linear', 'step': 0.10,
                     'profile': {'type': 'tube', 'width': round(2 * t['r'], 3), 'drop': 0.15, 'side': 'both'},
                     'points': [[round(v, 3) for v in t['a']], [round(v, 3) for v in t['b']]]})
    import json
    p = os.path.join(OUT_AN, 'collision_rail_candidates.json')
    with open(p, 'w') as fh:
        json.dump({'format': 1, 'rails': cand}, fh, indent=1)
    lines.append('  %d mover-set candidates (park proper, >= 0.6 m) written disabled in custom.json format to %s' % (
        len(cand), os.path.relpath(p, ROOT)))
    return lines


# ---- props (ymap entities with their own collision) ----
ASSETS = os.path.join(P.DATA, 'park_assets.json')
PROPS_DIR = os.path.join(OUT_AN, 'props')
# Fixed street furniture: its decoded collision goes into the prebake. Everything else (bins, cones, litter, signs,
# the mission ymap ss_24_sahara_delivery_*, unresolved names) keeps live sampling: its footprint is left uncovered.
FIXED = re.compile(r'bench|barrier_concrete|cement_block|breezeblock|busstop|planter|ss_24_pipe|streetlight')
SKIP_YMAP = re.compile(r'^ss_24_(lod|slod)')
TINY = 0.08  # bound height (m) below which a prop is ignored (litter, flat cardboard)


def _vicerpf(*args):
    return subprocess.run([VICERPF] + list(args), cwd=ROOT, capture_output=True, text=True, check=True).stdout


def prop_index(names):
    """name -> archive path of its .zft / .zdr (not core_bvh4), cached in props/index.json."""
    import json
    p = os.path.join(PROPS_DIR, 'index.json')
    idx = json.load(open(p)) if os.path.exists(p) else {}
    want = [n for n in names if n not in idx]
    if want:
        full = {}
        for ext in ('.zft', '.zdr'):
            for line in _vicerpf('find', P.GAME, '*' + ext).split():
                if 'core_bvh4' in line:
                    continue
                n = line.rsplit('/', 1)[-1][:-len(ext)]
                full.setdefault(n, line)  # fragments first
        for n in want:
            idx[n] = full.get(n)
        os.makedirs(PROPS_DIR, exist_ok=True)
        json.dump(idx, open(p, 'w'), indent=0, sort_keys=True)
    return idx


def prop_bounds(name, apath, virt_cache):
    """Decoded bound parts (archetype space) of one archetype, or (None, why)."""
    import json
    archive, entry = P.GAME + '/' + apath.rsplit('/', 1)[0], apath.rsplit('/', 1)[1]
    local = os.path.join(PROPS_DIR, *apath.split('/'))
    if archive not in virt_cache:
        virt_cache[archive] = {}
        for line in _vicerpf('--json', 'ls', archive).splitlines():
            try:
                j = json.loads(line)
            except ValueError:
                continue
            if j.get('path'):
                virt_cache[archive][j['path'].rsplit('/', 1)[-1]] = j.get('virtual') or j['size']
    if not os.path.exists(local):
        _vicerpf('extract', archive, '-o', PROPS_DIR, '-p', entry)
    if not os.path.exists(local):
        return None, 'extract failed'
    virt = virt_cache[archive].get(entry)
    parts, roots = zbn.load_embedded(local, virt)
    if not parts:
        return None, 'no embedded bound'
    return parts, '%d parts (composite at %#x, %d candidates)' % (len(parts), roots[0], len(roots))


def props_stage(grid_mover):
    """Returns (fixed prop triangles, list of uncover boxes (x0, y0, x1, y1), summary lines)."""
    import json
    d = json.load(open(ASSETS))
    ents = [e for e in d['entities'] if REGION[0] <= e['pos'][0] <= REGION[2] and REGION[1] <= e['pos'][1] <= REGION[3]
            and not SKIP_YMAP.match(e['ymap']) and e.get('kind') != 'structure']
    names = sorted({e['name'] for e in ents if e['name']})
    idx = prop_index(names)
    virt_cache, bounds = {}, {}
    for n in names:
        if not idx.get(n):
            bounds[n] = (None, 'no drawable / fragment found')
            continue
        try:
            bounds[n] = prop_bounds(n, idx[n], virt_cache)
        except (subprocess.CalledProcessError, ValueError, struct.error) as ex:
            bounds[n] = (None, 'decode error: %s' % ex)
    tris, unc, lines = [], [], []
    stat = {'fixed': 0, 'live': 0, 'tiny': 0, 'no bound': 0, 'unresolved': 0, 'above z cut': 0}
    dzs = []
    for e in ents:
        q = e['quat_ymap']
        m = zbn.quat_matrix((-q[0], -q[1], -q[2], q[3]), e['pos'], (e['scale'][0], e['scale'][0], e['scale'][1]))
        if not e['name']:
            stat['unresolved'] += 1
            x, y = e['pos'][0], e['pos'][1]
            if e['pos'][2] <= ZCUT:
                unc.append((x - 1.0, y - 1.0, x + 1.0, y + 1.0))
            continue
        parts, why = bounds[e['name']]
        if parts is None:
            # unknown collision: its 2 m square around the origin stays live (probed in game)
            stat['no bound'] += 1
            x, y = e['pos'][0], e['pos'][1]
            if e['pos'][2] <= ZCUT:
                unc.append((x - 1.0, y - 1.0, x + 1.0, y + 1.0))
            continue
        pl = zbn.place(parts, m)
        mn = [min(p.bbox[0][k] for p in pl) for k in range(3)]
        mx = [max(p.bbox[1][k] for p in pl) for k in range(3)]
        if mx[2] - mn[2] < TINY:
            stat['tiny'] += 1
            continue
        if mn[2] > ZCUT:
            stat['above z cut'] += 1
            continue
        if FIXED.search(e['name']) and 'sahara_delivery' not in e['ymap']:
            stat['fixed'] += 1
            for a, b, c, info in zbn.triangles(pl):
                n = tri_normal(a, b, c)
                if n and n[2] < -0.5:
                    continue
                tris.append((a, b, c))
            # placement check: the prop's lowest point vs the mover ground under it
            g = grid_mover.nearest((mn[0] + mx[0]) / 2, (mn[1] + mx[1]) / 2, mn[2])
            if g is not None:
                dzs.append(mn[2] - g)
                if abs(mn[2] - g) > 0.05:
                    lines.append('  placement check: %s at (%.2f, %.2f, %.2f): lowest bound point %.3f m above the mover '
                                 'ground under its centre (%s)' % (e['name'], *e['pos'], mn[2] - g, e['ymap']))
        else:
            stat['live'] += 1
            unc.append((mn[0] - 0.3, mn[1] - 0.3, mx[0] + 0.3, mx[1] + 0.3))
    found = sum(1 for v in bounds.values() if v[0] is not None)
    lines.append('props: %d entities in the region (lod / slod ymaps and the 9 structures left out), %d archetypes, %d '
                 'with a decoded embedded bound' % (len(ents), len(names), found))
    lines.append('props: %s' % stat)
    if dzs:
        a = sorted(abs(x) for x in dzs)
        lines.append('props: fixed props, lowest bound point - mover ground under its centre: median %.3f m, max %.3f m '
                     '(n %d)' % (a[len(a) // 2], a[-1], len(a)))
    for n in names:
        if FIXED.search(n):
            lines.append('  fixed archetype %s: %s' % (n, bounds[n][1]))
    miss = [n for n in names if bounds[n][0] is None]
    lines.append('  no bound (%d): %s' % (len(miss), ', '.join('%s (%s)' % (n, bounds[n][1]) for n in miss[:30])))
    return tris, unc, lines


# ---- writer ----
def write_cell(path, cx, cy, rect, cov, cw, ch, tris, kinds):
    h = struct.pack('<IIII16siiQII', 0x4B424B53, 2, IMAGE_SIZE, TIMESTAMP, PLUGIN_TAG.ljust(16, b'\0'), cx, cy, 0, 0, 1)
    lh = struct.pack('<5fB3xIQiiII', rect[0], rect[1], rect[2], rect[3], COV, 2, PREBAKE_TIME, MODEL_TAG, cw, ch,
                     len(tris), 0)
    assert len(h) == 56 and len(lh) == 52
    body = bytearray(h + lh + bytes(cov))
    for a, b, c in tris:
        body += struct.pack('<9fI', *a, *b, *c, 0)
    body += bytes(kinds)
    tmp = path + '.tmp'
    with open(tmp, 'wb') as f:
        f.write(body)
    os.replace(tmp, path)
    return len(body)


def main():
    t0 = time.time()
    ensure_raw()
    mover, hi = [], []
    for f in sorted(glob.glob(os.path.join(RAW, '*.zbn'))):
        (hi if os.path.basename(f).startswith('hi@') else mover).extend(zbn.load(f))
    log('gen_skate_park_prebake: %d mover parts, %d hi@ parts; region x %.0f..%.0f y %.0f..%.0f, z cut %.1f m' % (
        len(mover), len(hi), REGION[0], REGION[2], REGION[1], REGION[3], ZCUT))
    raw = zbn.triangles(mover, REGION)
    tri_in, prim_in, dropped = [], [], {'above z cut': 0, 'outside region': 0, 'primitive down faces': 0}
    for a, b, c, info in raw:
        m = ((a[0] + b[0] + c[0]) / 3, (a[1] + b[1] + c[1]) / 3)
        if not (REGION[0] <= m[0] <= REGION[2] and REGION[1] <= m[1] <= REGION[3]):
            dropped['outside region'] += 1
            continue
        if min(a[2], b[2], c[2]) > ZCUT:
            dropped['above z cut'] += 1
            continue
        if info[0] != zbn.P_TRI:
            n = tri_normal(a, b, c)
            if n and n[2] < -0.5:
                dropped['primitive down faces'] += 1
                continue
            prim_in.append((a, b, c))
        else:
            tri_in.append((a, b, c))
    log('input: %d triangles (%d polygon triangles + %d from primitives); left out: %s' % (
        len(tri_in) + len(prim_in), len(tri_in), len(prim_in), dropped))
    simp, mr, kr = simplify(tri_in)
    log('simplify: %d polygon triangles -> %d (%d coplanar regions re-triangulated, %d kept: holes / non-manifold / '
        'no gain)' % (len(tri_in), len(simp), mr, kr))
    final = simp + prim_in
    # coverage grid over the region
    grid = zbn_validate.Grid([(a, b, c) for a, b, c in final])
    prop_tris, unc, plines = props_stage(grid)
    for line in plines:
        log(line)
    final += prop_tris
    log('props: %d triangles of fixed props added; %d footprints left to live sampling' % (len(prop_tris), len(unc)))
    gx0, gy0 = math.floor(REGION[0]), math.floor(REGION[1])
    gw, gh = int(math.ceil(REGION[2]) - gx0), int(math.ceil(REGION[3]) - gy0)
    cov = bytearray(gw * gh)
    for j in range(gh):
        for i in range(gw):
            zs = [z for z in grid.zs(gx0 + i + 0.5, gy0 + j + 0.5) if z <= ZCUT]
            cov[j * gw + i] = 1 if zs else 0
    n_surf = sum(cov)
    for x0, y0, x1, y1 in unc:
        for j in range(max(0, int(math.floor(y0 - gy0))), min(gh, int(math.floor(y1 - gy0)) + 1)):
            for i in range(max(0, int(math.floor(x0 - gx0))), min(gw, int(math.floor(x1 - gx0)) + 1)):
                cov[j * gw + i] = 0
    log('coverage: %d of %d 1 m squares have a decoded upward surface below %.1f m; %d covered after the live-prop '
        'footprints (%d squares left to live sampling)' % (n_surf, gw * gh, ZCUT, sum(cov), n_surf - sum(cov)))
    os.makedirs(OUT_BIN, exist_ok=True)
    for f in glob.glob(os.path.join(OUT_BIN, '*.bin')):
        os.remove(f)
    cells = {}
    for t in final:
        m = ((t[0][0] + t[1][0] + t[2][0]) / 3, (t[0][1] + t[1][1] + t[2][1]) / 3)
        cells.setdefault((int(math.floor(m[0] / CELL)), int(math.floor(m[1] / CELL))), []).append(t)
    for cx in range(int(math.floor(gx0 / CELL)), int(math.floor((gx0 + gw - 1) / CELL)) + 1):
        for cy in range(int(math.floor(gy0 / CELL)), int(math.floor((gy0 + gh - 1) / CELL)) + 1):
            cells.setdefault((cx, cy), [])
    total = 0
    for (cx, cy), tl in sorted(cells.items()):
        ix0, iy0 = max(0, int(cx * CELL - gx0)), max(0, int(cy * CELL - gy0))
        ix1, iy1 = min(gw, int((cx + 1) * CELL - gx0)), min(gh, int((cy + 1) * CELL - gy0))
        if ix1 <= ix0 or iy1 <= iy0:
            rect, cw, ch, cg = (0.0, 0.0, 0.0, 0.0), 0, 0, b''
        else:
            rect = (gx0 + ix0, gy0 + iy0, gx0 + ix1, gy0 + iy1)
            cw, ch = ix1 - ix0, iy1 - iy0
            cg = bytes(cov[(iy0 + y) * gw + ix0 + x] for y in range(ch) for x in range(cw))
        kinds = []
        for a, b, c in tl:
            n = tri_normal(a, b, c)
            kinds.append(0 if n and n[2] >= 0.3 else 2)
        p = os.path.join(OUT_BIN, '%d_%d.bin' % (cx, cy))
        size = write_cell(p, cx, cy, rect, cg, cw, ch, tl, kinds)
        total += len(tl)
        log('cell %d_%d: %d triangles (%d ground, %d wall), layer rect (%.0f..%.0f, %.0f..%.0f) %d x %d squares, %d '
            'covered, %d bytes -> %s' % (cx, cy, len(tl), kinds.count(0), kinds.count(2), rect[0], rect[2], rect[1],
                                         rect[3], cw, ch, sum(cg), size, os.path.relpath(p, ROOT)))
    log('total %d triangles in %d cells' % (total, len(cells)))
    # views
    os.makedirs(OUT_AN, exist_ok=True)
    zinfo = [(a, b, c, (zbn.P_TRI, None, 0, 0)) for a, b, c in final]
    zbn.write_obj(os.path.join(OUT_AN, 'park_prebake.obj'), zinfo)
    lo_hi = zbn.write_height_png(os.path.join(OUT_AN, 'park_prebake_topdown.png'), zinfo, REGION, 0.1, (0.5, 5.5))
    log('views: park_prebake.obj, park_prebake_topdown.png (z colour %.1f..%.1f m, 0.1 m pixels, north up)' % lo_hi)
    rl = rails_vs_collision(mover, hi)
    open(os.path.join(OUT_AN, 'rails_vs_collision.log'), 'w').write('\n'.join(rl) + '\n')
    for line in rl[:5] + rl[-1:]:
        log(line)
    log('done in %.1f s' % (time.time() - t0))
    open(os.path.join(OUT_AN, 'gen_skate_park_prebake.log'), 'w').write('\n'.join(LOG) + '\n')


if __name__ == '__main__':
    main()
