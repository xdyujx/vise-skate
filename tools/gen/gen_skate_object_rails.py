"""User-authored grind rails (and extra collision) per world object for vise-skate: the offline half (2026-12-09).

The plugin's skate menu row "Mark for rail review" writes <bin>/plugins/skate/rails/review.json (camera ray hit, normal,
material, player pose and, when the ray hit an entity, its model key + pose). This tool turns each entry into a mesh
the editor (the modding workspace's skate-rail-editor, not in this repo) can show, and expands the saved per-model rails over every static placement
of that model, so the plugin needs no map lookup at run time. Notes: code/brain/world/skate/notes/2026-12-09-rail-editor.md.

Commands (Python 3.12, stdlib only, run with -I):
  index    [--jobs N] [--refresh]
           One-time placement index of every prop archetype placed by the map: every *_metadata.rpf under
           levels/americas/map is extracted (temp), every 8-aligned u64 that equals the name64 of a prop drawable /
           fragment (levels/americas/props, the maprails props list) is checked as an entity record (layout from
           gen_skate_map_rails.do_meta: quaternion at R-0x10 (conjugate it), position R+0x18, scale R+0x34 / R+0x38)
           and stored in extracted/_analysis/objrails/placements.sqlite (64 m cell index).
  resolve  --review FILE [--entry ID] [--radius 8] [--bin DIR]
           Per review entry: an entity hit -> the model's embedded bound (.zft / .zdr by name64) in model space; a map hit
           -> the prop placement whose bound passes nearest the hit (placement index) or, when nothing placed is that
           close, the static map collision (.zbn) around the hit in world space. Writes
           extracted/_analysis/objrails/meshes/<entry id>.json and resolved.json.
  model    --name NAME | --key 0x...   (test helper: mesh of one model, as an entity entry would get)
  expand   --rails FILE [--out FILE]
           Fills "placed" in object_rails.json: every placement (placement index) of each model listed under "models"
           whose "static" is not false. The plugin emits those rails at the placement pose.

Mesh JSON (editor input): {"id", "space": "model" | "world", "origin": [x,y,z] (world entries: vertices are relative to
it), "name", "model": "0x..." (model entries), "tris": [9 floats a triangle], "mats": [material id a triangle],
"hit": [x,y,z] in the mesh's space (or null), "auto_rails": [[[x,y,z], ...], ...] (same space), "pose": {...},
"context": {"tris": [...]} (map entries resolved to a prop: nearby static map triangles in model space, for orientation),
"info": "..."}.
"""
import argparse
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
from array import array
from concurrent.futures import ProcessPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import zbn  # noqa: E402
import gen_skate_entity_bounds as geb  # noqa: E402  (name64, find_root / walk / convex_hull for fragments)
import gen_skate_map_rails as gmr  # noqa: E402  (fast .zbn walk: load_file)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import skate_paths as P  # noqa: E402  (game dump, vicerpf, generated/ paths: setup.ps1)
ROOT = P.WORKROOT  # extraction caches live under generated/work
VICERPF = P.VICERPF
GAME = P.GAME
EXTRACT = os.path.join(ROOT, 'extracted')
AN = os.path.join(ROOT, 'extracted', '_analysis', 'objrails')
DB = os.path.join(AN, 'placements.sqlite')
MESHES = os.path.join(AN, 'meshes')
MODELS = os.path.join(AN, 'models')
ZBN_CACHE = os.path.join(AN, 'zbn')
TMP = os.path.join(AN, 'tmp')
MAPRAILS = os.path.join(ROOT, 'extracted', '_analysis', 'maprails')
PROPS_LIST = os.path.join(MAPRAILS, 'cache', 'props_list.txt')
GEOM_CACHE = os.path.join(MAPRAILS, 'cache', 'geom')
DEFAULT_BIN = P.BIN
CELL = 64.0
HIT_PROP_MAX = 0.20      # a placed prop's bound must pass this close to the hit to be "the object"
CONTEXT_R = 6.0          # map triangles shown around a resolved prop (m)

_log_f = None


def log(*a):
    s = ' '.join(str(x) for x in a)
    print(s, flush=True)
    if _log_f:
        _log_f.write(s + '\n')
        _log_f.flush()


def run(args):
    return subprocess.run(args, cwd=ROOT, capture_output=True, text=True)


def safe(p):
    return re.sub(r'[^A-Za-z0-9_.-]+', '_', p)[-150:]


def hexkey(k):
    return '0x%016X' % (k & ((1 << 64) - 1))


def parse_key(s):
    if isinstance(s, int):
        return s & ((1 << 64) - 1)
    return int(str(s), 0) & ((1 << 64) - 1)


# ======================================================================================================
# archetype names: name64 -> (name, archive path)
# ======================================================================================================
_names = None


def name_index():
    """name64 -> archive entry path (.zft preferred over .zdr) for props + every fragment (vehicles, etc.)."""
    global _names
    if _names is not None:
        return _names
    os.makedirs(AN, exist_ok=True)
    cache = os.path.join(AN, 'names.tsv')
    if not os.path.exists(cache):
        lines = []
        if os.path.exists(PROPS_LIST):
            lines += [x.strip() for x in open(PROPS_LIST, encoding='utf-8') if x.strip()]
        else:
            for pat in ('*.zft', '*.zdr'):
                r = run([VICERPF, 'find', GAME, pat])
                lines += [x.strip() for x in r.stdout.splitlines() if 'levels/americas/props/' in x]
        zft = os.path.join(EXTRACT, '_analysis', 'entity_bounds', 'zft_entries.txt')
        if os.path.exists(zft):
            lines += [x.strip() for x in open(zft, encoding='utf-8') if x.strip().endswith('.zft')]
        else:
            r = run([VICERPF, 'find', GAME, '*.zft'])
            lines += [x.strip() for x in r.stdout.splitlines() if x.strip().endswith('.zft')]
        out = {}
        for p in lines:
            name, ext = os.path.splitext(p.rsplit('/', 1)[-1])
            if ext not in ('.zft', '.zdr') or 'core_bvh4' in p:
                continue
            k = geb.name64(name)
            if k not in out or (ext == '.zft' and not out[k].endswith('.zft')):
                out[k] = p
        with open(cache, 'w', encoding='utf-8') as f:
            for k, p in sorted(out.items()):
                f.write('%s\t%s\n' % (hexkey(k), p))
    _names = {}
    for line in open(cache, encoding='utf-8'):
        k, p = line.rstrip('\n').split('\t')
        _names[int(k, 16)] = p
    return _names


def prop_keys():
    return {k for k, p in name_index().items() if 'levels/americas/props/' in p}


# ======================================================================================================
# placement index (stage "index")
# ======================================================================================================
def scan_meta(rpf, keys_path, refresh=False):
    """Worker: entity records of known prop archetypes in one *_metadata.rpf -> list of tuples."""
    out_p = os.path.join(AN, 'meta', safe(rpf) + '.json')
    if not refresh and os.path.exists(out_p):
        try:
            return json.load(open(out_p, encoding='utf-8'))
        except ValueError:
            pass
    keys = set(int(x, 16) for x in open(keys_path, encoding='utf-8').read().split())
    tmp = os.path.join(TMP, safe(rpf))
    shutil.rmtree(tmp, ignore_errors=True)
    run([VICERPF, 'extract', P.GAME + '/' + rpf, '-o', tmp])
    ents, nfiles, nbytes, cand = [], 0, 0, 0
    # files by path and keys sorted: the record order (and so the dedupe in cmd_index) is deterministic (vise-skate-gen
    # placement-index writes the same rows)
    files = sorted(os.path.relpath(os.path.join(dp, f), tmp).replace('\\', '/') for dp, _, fs in os.walk(tmp) for f in fs)
    for ymap in files:
        d = open(os.path.join(tmp, ymap), 'rb').read()
        nfiles += 1
        nbytes += len(d)
        n8 = len(d) // 8
        if n8 < 8:
            continue
        a = array('Q')
        a.frombytes(d[:n8 * 8])
        hits = keys.intersection(a)
        if not hits:
            continue
        for k in sorted(hits):
            pk = struct.pack('<Q', k)
            R = d.find(pk)
            while R >= 0:
                if R % 8 == 0 and R >= 0x10 and R + 0x3C <= len(d):
                    cand += 1
                    q = struct.unpack_from('<4f', d, R - 0x10)
                    pos = struct.unpack_from('<3f', d, R + 0x18)
                    sxy, sz = struct.unpack_from('<2f', d, R + 0x34)
                    if (all(math.isfinite(c) for c in q) and abs(sum(c * c for c in q) - 1) <= 1e-3 and
                            all(math.isfinite(c) and abs(c) < 30000 for c in pos) and
                            0.05 < sxy < 20 and 0.05 < sz < 20):
                        ents.append([hexkey(k), round(pos[0], 4), round(pos[1], 4), round(pos[2], 4),
                                     [round(c, 6) for c in q], round(sxy, 5), round(sz, 5), ymap])
                R = d.find(pk, R + 1)
    shutil.rmtree(tmp, ignore_errors=True)
    res = dict(rpf=rpf, files=nfiles, bytes=nbytes, candidates=cand, ents=ents)
    os.makedirs(os.path.dirname(out_p), exist_ok=True)
    json.dump(res, open(out_p, 'w', encoding='utf-8'))
    return res


def cmd_index(args):
    t0 = time.time()
    os.makedirs(AN, exist_ok=True)
    keys = prop_keys()
    kp = os.path.join(AN, 'prop_keys.txt')
    with open(kp, 'w', encoding='utf-8') as f:
        f.write('\n'.join(hexkey(k) for k in sorted(keys)))
    r = run([VICERPF, 'find', GAME, '*_metadata.rpf'])
    metas = sorted(x.strip() for x in r.stdout.splitlines() if 'levels/americas/map/' in x)
    log('index: %d prop archetype keys, %d *_metadata.rpf containers' % (len(keys), len(metas)))
    rows, nfiles, nbytes, cand = [], 0, 0, 0
    with ProcessPoolExecutor(args.jobs) as ex:
        futs = [ex.submit(scan_meta, m, kp, args.refresh) for m in metas]
        for i, f in enumerate(futs):  # container order: the dedupe below keeps the same record every run
            d = f.result()
            rows += [(d['rpf'],) + tuple(e) for e in d['ents']]
            nfiles += d['files']
            nbytes += d['bytes']
            cand += d['candidates']
            P.progress(i + 1, len(metas), 'containers %d / %d' % (i + 1, len(metas)), 0, 95)
            if (i + 1) % 20 == 0:
                log('  %d / %d containers, %d records so far (%.0f s)' % (i + 1, len(metas), len(rows), time.time() - t0))
    if os.path.exists(DB):
        os.remove(DB)
    con = sqlite3.connect(DB)
    con.execute('CREATE TABLE p (n64 TEXT, x REAL, y REAL, z REAL, qx REAL, qy REAL, qz REAL, qw REAL, sxy REAL, '
                'sz REAL, cx INTEGER, cy INTEGER, ymap TEXT, rpf TEXT)')
    seen = set()
    n = 0
    for rpf, k, x, y, z, q, sxy, sz, ymap in rows:
        key = (k, round(x, 2), round(y, 2), round(z, 2))
        if key in seen:  # lod copies / variants: one record per model + position
            continue
        seen.add(key)
        con.execute('INSERT INTO p VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?)',
                    (k, x, y, z, q[0], q[1], q[2], q[3], sxy, sz, int(math.floor(x / CELL)), int(math.floor(y / CELL)),
                     ymap, rpf))
        n += 1
    con.execute('CREATE INDEX pc ON p (cx, cy)')
    con.execute('CREATE INDEX pk ON p (n64)')
    con.commit()
    con.close()
    log('index: %d metadata files (%.2f GB), %d name64 matches, %d valid records -> %d placements (deduped) in %s, '
        '%.0f s' % (nfiles, nbytes / 1e9, cand, len(rows), n, DB, time.time() - t0))


def placements_near(x, y, r):
    if not os.path.exists(DB):
        return []
    con = sqlite3.connect(DB)
    c0, c1 = int(math.floor((x - r) / CELL)), int(math.floor((x + r) / CELL))
    d0, d1 = int(math.floor((y - r) / CELL)), int(math.floor((y + r) / CELL))
    rows = con.execute('SELECT n64, x, y, z, qx, qy, qz, qw, sxy, sz, ymap FROM p WHERE cx BETWEEN ? AND ? AND cy '
                       'BETWEEN ? AND ?', (c0, c1, d0, d1)).fetchall()
    con.close()
    return [r_ for r_ in rows if (r_[1] - x) ** 2 + (r_[2] - y) ** 2 <= r * r]


def placements_of(key):
    if not os.path.exists(DB):
        return []
    con = sqlite3.connect(DB)
    rows = con.execute('SELECT n64, x, y, z, qx, qy, qz, qw, sxy, sz, ymap FROM p WHERE n64 = ?', (hexkey(key),)).fetchall()
    con.close()
    return rows


# ======================================================================================================
# geometry helpers
# ======================================================================================================
def qconj(q):
    return (-q[0], -q[1], -q[2], q[3])


def qrot(q, v):
    x, y, z, w = q
    cx, cy, cz = y * v[2] - z * v[1], z * v[0] - x * v[2], x * v[1] - y * v[0]
    ccx, ccy, ccz = y * cz - z * cy, z * cx - x * cz, x * cy - y * cx
    return (v[0] + 2 * (w * cx + ccx), v[1] + 2 * (w * cy + ccy), v[2] + 2 * (w * cz + ccz))


def place_point(pl, v):
    """Model point -> world for a placement row (stored quaternion conjugated, as gen_skate_map_rails)."""
    q = qconj(pl[4:8])
    s = (pl[8], pl[8], pl[9])
    w = qrot(q, (v[0] * s[0], v[1] * s[1], v[2] * s[2]))
    return (w[0] + pl[1], w[1] + pl[2], w[2] + pl[3])


def unplace_point(pl, w):
    """World point -> model space for a placement row."""
    q = pl[4:8]  # inverse of the conjugate
    v = qrot(q, (w[0] - pl[1], w[1] - pl[2], w[2] - pl[3]))
    return (v[0] / pl[8], v[1] / pl[8], v[2] / pl[9])


def pt_tri_dist2(p, a, b, c):
    """Squared distance point - triangle (Ericson, Real-Time Collision Detection 5.1.5)."""
    def sub(u, v): return (u[0] - v[0], u[1] - v[1], u[2] - v[2])
    def dot(u, v): return u[0] * v[0] + u[1] * v[1] + u[2] * v[2]
    ab, ac, ap = sub(b, a), sub(c, a), sub(p, a)
    d1, d2 = dot(ab, ap), dot(ac, ap)
    if d1 <= 0 and d2 <= 0:
        q = a
    else:
        bp = sub(p, b)
        d3, d4 = dot(ab, bp), dot(ac, bp)
        if d3 >= 0 and d4 <= d3:
            q = b
        else:
            vc = d1 * d4 - d3 * d2
            if vc <= 0 and d1 >= 0 and d3 <= 0:
                t = d1 / (d1 - d3)
                q = (a[0] + ab[0] * t, a[1] + ab[1] * t, a[2] + ab[2] * t)
            else:
                cp = sub(p, c)
                d5, d6 = dot(ab, cp), dot(ac, cp)
                if d6 >= 0 and d5 <= d6:
                    q = c
                else:
                    vb = d5 * d2 - d1 * d6
                    if vb <= 0 and d2 >= 0 and d6 <= 0:
                        t = d2 / (d2 - d6)
                        q = (a[0] + ac[0] * t, a[1] + ac[1] * t, a[2] + ac[2] * t)
                    else:
                        va = d3 * d6 - d5 * d4
                        if va <= 0 and (d4 - d3) >= 0 and (d5 - d6) >= 0:
                            t = (d4 - d3) / ((d4 - d3) + (d5 - d6))
                            q = (b[0] + (c[0] - b[0]) * t, b[1] + (c[1] - b[1]) * t, b[2] + (c[2] - b[2]) * t)
                        else:
                            den = 1.0 / (va + vb + vc) if (va + vb + vc) != 0 else 0.0
                            v, w = vb * den, vc * den
                            q = (a[0] + ab[0] * v + ac[0] * w, a[1] + ab[1] * v + ac[1] * w, a[2] + ab[2] * v + ac[2] * w)
    d = sub(p, q)
    return dot(d, d)


def min_dist(p, tris):
    best = float('inf')
    for i in range(0, len(tris), 9):
        a, b, c = tris[i:i + 3], tris[i + 3:i + 6], tris[i + 6:i + 9]
        lo = [min(a[k], b[k], c[k]) for k in range(3)]
        hi = [max(a[k], b[k], c[k]) for k in range(3)]
        g = sum(max(lo[k] - p[k], 0, p[k] - hi[k]) ** 2 for k in range(3))
        if g >= best:
            continue
        best = min(best, pt_tri_dist2(p, a, b, c))
    return math.sqrt(best)


# ======================================================================================================
# model meshes (model space)
# ======================================================================================================
def extract_entry(path):
    arch, name = path.rsplit('/', 1)
    dst = os.path.join(EXTRACT, *arch.split('/'), name)
    if not os.path.exists(dst):
        run([VICERPF, 'extract', os.path.join(GAME, *arch.split('/')), '-o', EXTRACT, '-p', name])
    return dst if os.path.exists(dst) else None


def model_mesh(key):
    """Model-space bound triangles of a model key: dict(name, path, tris, mats, info) or None. Cached."""
    os.makedirs(MODELS, exist_ok=True)
    cp = os.path.join(MODELS, hexkey(key)[2:] + '.json')
    if os.path.exists(cp):
        return json.load(open(cp, encoding='utf-8'))
    path = name_index().get(key)
    if not path:
        return None
    name = os.path.splitext(path.rsplit('/', 1)[-1])[0]
    local = extract_entry(path)
    res = dict(name=name, path=path, key=hexkey(key), tris=[], mats=[], info='')
    if not local:
        res['info'] = 'extract failed'
    else:
        try:
            parts, roots = zbn.load_embedded(local)
            tl = zbn.triangles(parts, seg=10)
            for a, b, c, info in tl:
                res['tris'] += [round(v, 4) for v in a + b + c]
                res['mats'].append(int(info[3]))
            res['info'] = 'zbn: %d parts, %d triangles (raw polygons; round primitives tessellated)' % (len(parts), len(tl))
        except (ValueError, struct.error, IndexError, KeyError) as e:
            res['info'] = 'zbn decode failed (%s); ' % e
        if not res['tris']:  # vehicles: child type 8 (wheels) -> the entity-bounds walk, convex hulls
            try:
                b = open(local, 'rb').read()
                o = geb.find_root(b)
                pieces, counts = [], {}
                if o is not None:
                    geb.walk(b, o, None, pieces, counts)
                for p in pieces:
                    if p.kind == 'mesh':
                        for t in p.tris:
                            res['tris'] += [round(v, 4) for v in t[0] + t[1] + t[2]]
                            res['mats'].append(0)
                    else:
                        faces, pts = geb.convex_hull(p.pts)
                        for f in faces or []:
                            res['tris'] += [round(v, 4) for v in pts[f[0]] + pts[f[1]] + pts[f[2]]]
                            res['mats'].append(0)
                res['info'] += 'entity-bounds walk: %d pieces, %d triangles (convex hulls)' % (len(pieces), len(res['mats']))
            except (ValueError, struct.error, IndexError, KeyError, TypeError) as e:
                res['info'] += 'entity-bounds walk failed (%s)' % e
    json.dump(res, open(cp, 'w', encoding='utf-8'))
    return res


def auto_rails_model(key, bin_dir):
    """Entity-bounds lips (<bin>/plugins/skate/cache/bounds/<key>.rails), model space."""
    p = os.path.join(bin_dir, 'plugins', 'skate', 'cache', 'bounds', hexkey(key)[2:] + '.rails')
    out = []
    if os.path.exists(p):
        for line in open(p, encoding='utf-8'):
            v = line.split()
            if len(v) == 6:
                try:
                    f = [float(x) for x in v]
                    out.append([f[0:3], f[3:6]])
                except ValueError:
                    pass
    return out


# ======================================================================================================
# static map collision near a point (world space)
# ======================================================================================================
def containers_at(p, margin):
    out = []
    if not os.path.isdir(GEOM_CACHE):
        return out
    for f in os.listdir(GEOM_CACHE):
        try:
            d = json.load(open(os.path.join(GEOM_CACHE, f), encoding='utf-8'))
        except ValueError:
            continue
        bb = d.get('stats', {}).get('bbox')
        if not bb:
            continue
        if all(bb[0][k] - margin <= p[k] <= bb[1][k] + margin for k in range(3)):
            vol = 1.0
            for k in range(3):
                vol *= max(1.0, bb[1][k] - bb[0][k])
            out.append((vol, d['rpf']))
    return [r for _, r in sorted(out)]


def container_files(rpf):
    """Extracted .zbn files of a container + a cached per-file bbox list."""
    d = os.path.join(ZBN_CACHE, safe(rpf))
    idx_p = d + '.bbox.json'
    if os.path.exists(idx_p):
        return d, json.load(open(idx_p, encoding='utf-8'))
    shutil.rmtree(d, ignore_errors=True)
    run([VICERPF, 'extract', P.GAME + '/' + rpf, '-p', '*.zbn', '-o', d])
    idx = []
    for dp, _, fs in os.walk(d):
        for f in fs:
            if not f.endswith('.zbn'):
                continue
            fp = os.path.join(dp, f)
            try:
                geos, prims = gmr.load_file(fp)
            except (ValueError, struct.error, IndexError):
                continue
            lo, hi = [1e9] * 3, [-1e9] * 3
            for g in geos:
                for k in range(3):
                    lo[k] = min(lo[k], g.bbox[0][k])
                    hi[k] = max(hi[k], g.bbox[1][k])
            for _, dd, _ in prims:
                pts = dd if isinstance(dd, list) else [dd[0], dd[1]]
                for q in pts:
                    for k in range(3):
                        lo[k] = min(lo[k], q[k] - 0.5)
                        hi[k] = max(hi[k], q[k] + 0.5)
            if lo[0] <= hi[0]:
                idx.append([os.path.relpath(fp, d), lo, hi])
    json.dump(idx, open(idx_p, 'w', encoding='utf-8'))
    return d, idx


def map_tris_near(p, r, log_lines):
    """Static map collision triangles with a vertex box meeting the cube of half size r around p (world space)."""
    lo_q = [p[k] - r for k in range(3)]
    hi_q = [p[k] + r for k in range(3)]
    tris, mats, files = [], [], []

    def meets(a, b, c):
        for k in range(3):
            if max(a[k], b[k], c[k]) < lo_q[k] or min(a[k], b[k], c[k]) > hi_q[k]:
                return False
        return True
    for rpf in containers_at(p, r):
        d, idx = container_files(rpf)
        for rel, lo, hi in idx:
            if any(hi[k] < lo_q[k] or lo[k] > hi_q[k] for k in range(3)):
                continue
            try:
                geos, prims = gmr.load_file(os.path.join(d, rel))
            except (ValueError, struct.error, IndexError):
                continue
            n0 = len(mats)
            for g in geos:
                if any(g.bbox[1][k] < lo_q[k] or g.bbox[0][k] > hi_q[k] for k in range(3)):
                    continue
                V = g.verts()
                for i0, i1, i2 in g.tris():
                    a, b, c = V[i0], V[i1], V[i2]
                    if meets(a, b, c):
                        tris += [round(v, 4) for v in a + b + c]
                        mats.append(1 if os.path.basename(rel).startswith('hi@') else 0)
                for kind, dd in g.prims():
                    prims.append((kind, dd, 0))
            for kind, dd, _ in prims:
                tl = zbn.box_tris(dd) if kind == 'box' else zbn.tube_tris(dd[0], dd[1], dd[2],
                                                                          'sphere' if kind == 'capsule' else 'flat', 8)
                for a, b, c in tl:
                    if meets(a, b, c):
                        tris += [round(v, 4) for v in tuple(a) + tuple(b) + tuple(c)]
                        mats.append(1 if os.path.basename(rel).startswith('hi@') else 0)
            if len(mats) > n0:
                files.append('%s:%s (%d)' % (rpf.rsplit('/', 1)[-1], rel, len(mats) - n0))
    log_lines.append('map collision near (%.2f, %.2f, %.2f) r %.1f: %d triangles from %d files' %
                     (p[0], p[1], p[2], r, len(mats), len(files)))
    return tris, mats, files


def prebake_rails_near(p, r, bin_dir):
    """Map rails (SKRL v1 cells, install folder) within r of p (world)."""
    d = os.path.join(bin_dir, 'plugins', 'skate', 'rails', 'prebake')
    if not os.path.isdir(d):
        d = os.path.join(MAPRAILS, 'prebake')
    out = []
    for cx in range(int(math.floor((p[0] - r) / CELL)), int(math.floor((p[0] + r) / CELL)) + 1):
        for cy in range(int(math.floor((p[1] - r) / CELL)), int(math.floor((p[1] + r) / CELL)) + 1):
            fp = os.path.join(d, '%d_%d.bin' % (cx, cy))
            if not os.path.exists(fp):
                continue
            b = open(fp, 'rb').read()
            if b[:4] != b'SKRL':
                continue
            n = struct.unpack_from('<I', b, 16)[0]
            o = 24
            for _ in range(n):
                if o + 16 > len(b):
                    break
                npts = b[o + 2]
                o += 16
                pts = [list(struct.unpack_from('<3f', b, o + 12 * i)) for i in range(npts)]
                o += 12 * npts
                if any((q[0] - p[0]) ** 2 + (q[1] - p[1]) ** 2 <= r * r for q in pts):
                    out.append(pts)
    return out


# ======================================================================================================
# resolve
# ======================================================================================================
def entry_point(e, k):
    v = e.get(k)
    return tuple(float(x) for x in v) if isinstance(v, list) and len(v) >= 3 else None


def resolve_entry(e, radius, bin_dir):
    lines = []
    eid = str(e.get('id'))
    hit = entry_point(e, 'hit')
    ent = e.get('entity') or {}
    model = parse_key(ent['model']) if ent.get('model') else 0
    out = dict(id=eid, space='model', origin=[0, 0, 0], name='', model=None, tris=[], mats=[], hit=None, auto_rails=[],
               pose=None, context=None, info='', entry=e)
    if model:
        m = model_mesh(model)
        out['model'] = hexkey(model)
        if not m or not m['tris']:
            out['info'] = 'entity model %s: %s' % (hexkey(model), 'no bound found (name64 not in the archive index, or a '
                                                    'drawable without collision)' if not m else m['info'])
            out['target'] = 'unresolved'
            return out
        out.update(name=m['name'], tris=m['tris'], mats=m['mats'])
        out['auto_rails'] = auto_rails_model(model, bin_dir)
        pose = dict(kind='entity', pos=ent.get('pos'), axes=ent.get('axes'))
        out['pose'] = pose
        if hit and ent.get('pos') and ent.get('axes'):
            # world -> model with the captured axes (scale in the axes): solve A x = h - o
            A = ent['axes']
            o_ = ent['pos']
            hv = [hit[k] - o_[k] for k in range(3)]
            out['hit'] = list(solve3(A, hv))
        out['target'] = 'entity'
        out['info'] = 'entity type %s, model %s (%s): %s' % (ent.get('type'), m['name'], hexkey(model), m['info'])
        return out
    if not hit:
        p = entry_point(e, 'player')
        if not p:
            out['info'] = 'no hit and no player position'
            out['target'] = 'unresolved'
            return out
        hit = p
        lines.append('no ray hit: using the player position')
    # map hit: nearest placed prop bound vs static map collision
    best = None
    for pl in placements_near(hit[0], hit[1], 40.0):
        key = int(pl[0], 16)
        m = model_mesh(key)
        if not m or not m['tris']:
            continue
        hm = unplace_point(pl, hit)
        d = min_dist(hm, m['tris'])
        if best is None or d < best[0]:
            best = (d, pl, m, hm)
    if best:
        lines.append('nearest placed prop bound: %s at (%.2f, %.2f, %.2f), %.3f m from the hit' %
                     (best[2]['name'], best[1][1], best[1][2], best[1][3], best[0]))
    else:
        lines.append('no placed prop near the hit (placement index %s)' % ('missing: run "index"' if not os.path.exists(DB) else 'ok'))
    mt, mm, files = map_tris_near(hit, radius, lines)
    org = [round(hit[0], 1), round(hit[1], 1), round(hit[2], 1)]
    md = min_dist(hit, mt) if mt else float('inf')
    lines.append('static map collision: %.3f m from the hit' % md)
    if best and best[0] <= HIT_PROP_MAX and best[0] <= md + 0.02:
        d, pl, m, hm = best
        key = int(pl[0], 16)
        out.update(name=m['name'], model=hexkey(key), tris=m['tris'], mats=m['mats'], hit=list(hm), target='placement')
        out['pose'] = dict(kind='placement', pos=list(pl[1:4]), quat=list(qconj(pl[4:8])), scale=[pl[8], pl[8], pl[9]],
                           ymap=pl[10])
        out['auto_rails'] = auto_rails_model(key, bin_dir)
        ctx = []
        for i in range(0, len(mt), 9):
            for j in range(3):
                ctx += [round(v, 4) for v in unplace_point(pl, mt[i + 3 * j:i + 3 * j + 3])]
        out['context'] = dict(tris=ctx)
        out['placements'] = len(placements_of(key))
    else:
        loc = []
        for i in range(0, len(mt), 3):
            loc += [round(mt[i] - org[0], 4), round(mt[i + 1] - org[1], 4), round(mt[i + 2] - org[2], 4)]
        out.update(space='world', origin=org, name='map near (%.1f, %.1f, %.1f)' % hit, tris=loc, mats=mm,
                   hit=[hit[0] - org[0], hit[1] - org[1], hit[2] - org[2]], target='map')
        out['auto_rails'] = [[[q[0] - org[0], q[1] - org[1], q[2] - org[2]] for q in r_]
                             for r_ in prebake_rails_near(hit, radius, bin_dir)]
        out['files'] = files
    out['info'] = '; '.join(lines)
    return out


def solve3(A, b):
    """x with x0*A[0] + x1*A[1] + x2*A[2] = b (A rows = model axes in world, scale included)."""
    c0, c1, c2 = A
    det = (c0[0] * (c1[1] * c2[2] - c1[2] * c2[1]) - c1[0] * (c0[1] * c2[2] - c0[2] * c2[1]) +
           c2[0] * (c0[1] * c1[2] - c0[2] * c1[1]))
    if abs(det) < 1e-9:
        return (0.0, 0.0, 0.0)

    def d3(u, v, w):
        return u[0] * (v[1] * w[2] - v[2] * w[1]) - v[0] * (u[1] * w[2] - u[2] * w[1]) + w[0] * (u[1] * v[2] - u[2] * v[1])
    return (d3(b, c1, c2) / det, d3(c0, b, c2) / det, d3(c0, c1, b) / det)


def load_review(path):
    d = json.load(open(path, encoding='utf-8'))
    return d.get('entries', d if isinstance(d, list) else [])


def cmd_resolve(args):
    os.makedirs(MESHES, exist_ok=True)
    entries = load_review(args.review)
    done = []
    for e in entries:
        if args.entry and str(e.get('id')) != args.entry:
            continue
        t0 = time.time()
        m = resolve_entry(e, args.radius, args.bin)
        p = os.path.join(MESHES, safe(str(e.get('id'))) + '.json')
        json.dump(m, open(p, 'w', encoding='utf-8'))
        log('entry %s: %s, %s, %d triangles, %.1f s: %s' % (e.get('id'), m.get('target'), m.get('name'),
                                                           len(m['tris']) // 9, time.time() - t0, m['info']))
        done.append(dict(id=m['id'], target=m.get('target'), name=m.get('name'), model=m.get('model'), mesh=p,
                         tris=len(m['tris']) // 9))
    json.dump(done, open(os.path.join(AN, 'resolved.json'), 'w', encoding='utf-8'), indent=1)


def cmd_model(args):
    key = parse_key(args.key) if args.key else geb.name64(args.name)
    m = model_mesh(key)
    if not m:
        log('model %s: not in the archive index' % hexkey(key))
        return
    log('model %s %s: %d triangles; %s' % (hexkey(key), m['name'], len(m['tris']) // 9, m['info']))
    pl = placements_of(key)
    log('  %d placements in the index' % len(pl))
    for r_ in pl[:10]:
        log('    (%.2f, %.2f, %.2f) scale %.2f / %.2f  %s' % (r_[1], r_[2], r_[3], r_[8], r_[9], r_[10]))


# ======================================================================================================
# expand: static placements of authored models
# ======================================================================================================
def expand_rails(doc):
    """Fills doc["placed"] from the placement index; returns (placements, models with placements)."""
    placed = []
    nm = 0
    for k, m in (doc.get('models') or {}).items():
        if m.get('static') is False or not (m.get('rails') or m.get('collision')):
            continue
        rows = placements_of(parse_key(k))
        if rows:
            nm += 1
        for r_ in rows:
            placed.append(dict(model=hexkey(parse_key(k)), pos=[r_[1], r_[2], r_[3]], quat=list(qconj(r_[4:8])),
                               scale=[r_[8], r_[8], r_[9]]))
    doc['placed'] = placed
    doc['placed_note'] = ('generated by gen_skate_object_rails.py expand %s from %s; world = pos + quat * (scale * p)' %
                          (time.strftime('%Y-%m-%d %H:%M'), 'the placement index' if os.path.exists(DB) else
                           'NO placement index (run "index")'))
    return len(placed), nm


def cmd_expand(args):
    doc = json.load(open(args.rails, encoding='utf-8'))
    n, nm = expand_rails(doc)
    out = args.out or args.rails
    tmp = out + '.tmp'
    json.dump(doc, open(tmp, 'w', encoding='utf-8'), indent=1)
    os.replace(tmp, out)
    log('expand: %d static placements of %d authored models -> %s' % (n, nm, out))


def main():
    global _log_f
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sp = ap.add_subparsers(dest='cmd', required=True)
    a = sp.add_parser('index')
    a.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 8) - 1))
    a.add_argument('--refresh', action='store_true')
    a = sp.add_parser('resolve')
    a.add_argument('--review', required=True)
    a.add_argument('--entry')
    a.add_argument('--radius', type=float, default=8.0)
    a.add_argument('--bin', default=DEFAULT_BIN)
    a = sp.add_parser('model')
    a.add_argument('--name')
    a.add_argument('--key')
    a = sp.add_parser('expand')
    a.add_argument('--rails', required=True)
    a.add_argument('--out')
    args = ap.parse_args()
    os.makedirs(AN, exist_ok=True)
    _log_f = open(os.path.join(AN, 'objrails.log'), 'a', encoding='utf-8')
    log('---- %s %s' % (time.strftime('%Y-%m-%d %H:%M:%S'), ' '.join(sys.argv[1:])))
    {'index': cmd_index, 'resolve': cmd_resolve, 'model': cmd_model, 'expand': cmd_expand}[args.cmd](args)


if __name__ == '__main__':
    main()
