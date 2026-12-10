"""vise-skate card previews: small rendered thumbnails of every board / ramp model for the LB card (2026-12-09 preview).

Game-derived images (GTA VI 1.0.2.1 archives): each model's own drawable mesh and diffuse texture, rendered offline to a
small transparent PNG in the card's style. For the repo audit: data read from the game, written into generated/ only:
the runtime data file generated/data/skate_previews.bin (the plugin loads it at startup; 2026-12-09 runtime-data), the
PNGs in generated/data/previews/ and a reference header (tests and tools only; the plugin does not include it).

For each accepted row of generated/data/board_models.json and generated/data/ramp_models.json this script:
  1. converts the model's drawable / fragment to glTF with vicerpf (`convert`; the .glb holds the high LOD as one node,
     POSITION + TEXCOORD_0 + indices per primitive, one PNG base-colour texture per material); the glTF is Y-up:
     game model axes = (gx, -gz, gy), as gen_skate_board_models.glb_vertices;
  2. orients it in a fixed view per group: boards / jokes lie on their deck (the json's up / nose axes), nose to the
     upper right, seen from 58 deg above (like the card's drawn skateboard icon); weapons from the side (8 deg), barrel
     to the upper right; ramps z up, rising away to the upper right, seen from 28 deg above (3/4 view);
  3. rasterises the triangles (orthographic, z-buffer, 3 x 3 supersampling), colour = the material's texture at the
     pixel's UV (box-filtered to <= 64 px first, so a far texture reads as its average), flat-shaded from the upper
     left (doubleSided: the normal faces the viewer), then pulled toward the card's greys (`SAT`, `LIFT`);
  4. fits the result into a SIZE x SIZE square (margin MARGIN), adds a soft dark rim around the silhouette (it reads
     over any scene, like the drawn icon's rim) and writes it as a premultiplied-friendly straight-alpha RGBA PNG.

The plain "skateboard" board has no row here: its deck is our own edited zdr (gen_skateboard_zdr.py, a loose file
vicerpf cannot convert) and the card's drawn skateboard icon already is a skateboard (hud_overlay.cpp falls back to it).

Outputs (paths relative to the workspace root):
  generated/data/previews/<board|ramp>_<id>.png                     one image per model (SIZE x SIZE, RGBA)
  generated/data/skate_previews.bin                  --bin (runtime data file, magic SKPV; installed to
                                                     plugins/skate/data/; the PNG bytes, decoded with WIC at runtime)
  generated/include/skate_previews_data.hpp          --header (the same PNG bytes as C++ arrays: reference for
                                                     tests/skate_data_test.cpp; not compiled into the plugin)
  extracted/_analysis/card-render/2026-12-09-preview/contact_sheet.png  --sheet (every image over the card's slot colour)

Usage:
  python -I tools/gen/gen_skate_previews.py
      [--header PATH] [--bin PATH] [--sheet PATH] [--only ID,ID] [--size N]

skate_previews.bin payload (after the 32-byte header of skate_datafile.py; entry count = images), per image in the
header's kImages order:
  str key ("board:<id>" / "ramp:<id>"), u32 png length, png bytes
"""
import argparse
import json
import math
import os
import struct
import subprocess
import sys
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import gen_skate_board_models as bm  # noqa: E402
import skate_paths as P  # noqa: E402  (game dump, vicerpf, generated/ paths: setup.ps1)
import skate_datafile as DF  # noqa: E402  (runtime data files: header, CRC, build)

ROOT = bm.ROOT
VICERPF = bm.VICERPF
GAME_EXE = P.GAME_EXE
WORK = os.path.join(ROOT, 'extracted', '_analysis', 'board_models')  # the board generator's glb cache (same layout)
BOARDS_JSON = os.path.join(P.DATA, 'board_models.json')
RAMPS_JSON = os.path.join(P.DATA, 'ramp_models.json')
OUT_DIR = os.path.join(P.DATA, 'previews')
OUT_HDR = os.path.join(P.INCLUDE, 'skate_previews_data.hpp')
OUT_BIN = os.path.join(P.DATA, 'skate_previews.bin')
OUT_SHEET = os.path.join(ROOT, 'extracted', '_analysis', 'card-render', '2026-12-09-preview', 'contact_sheet.png')

SIZE = 128    # stored image side (px): the card draws it at legend_preview_size x scale (96 at 1080p -> 128 at 1440p)
SS = 3        # supersampling per axis
MARGIN = 0.06
SAT = 0.62    # saturation kept (the card's icons are grey; a little colour tells the models apart)
LIFT = 0.10   # floor added to every channel (dark textures stay readable on the dark slot)
TEX_MAX = 64  # textures box-filtered down to this before sampling
EXPOSE = 0.56  # covered pixels' mean luminance is scaled toward this (gain 0.8..3: dark guns read on the dark slot)

# (id, material index) -> plain colour for faces whose texture vicerpf could not resolve (it lives in another texture
# dictionary): the stop signs' faces are an untextured material 1 [static: glb materials of both models]
PLAIN = {('stop_plate', 1): (196, 38, 38), ('stop_pole', 1): (196, 38, 38)}

# view per group: (elevation deg, yaw of the nose / rise direction on screen deg (0 = right, 90 = up), roll unused)
VIEW = {
    'boards': (58.0, 38.0),
    'jokes': (40.0, 30.0),
    'weapons': (8.0, 26.0),
    'ramps': (28.0, 55.0),
    'ledges': (30.0, 20.0),
    'rails': (30.0, 20.0),
    # 2026-12-09 forge2: the park editor's other palette categories (ramp_models.json 'group' = category id)
    'bowls': (30.0, 30.0),
    'park': (30.0, 25.0),
    'misc': (30.0, 25.0),
}


# ---------------------------------------------------------------------------------------------------------------------
# PNG read / write (stdlib only: no numpy / Pillow on this machine)
# ---------------------------------------------------------------------------------------------------------------------
def png_decode(data):
    """-> (w, h, rgba bytearray). 8-bit colour types 0, 2, 3, 4, 6, non-interlaced (what vicerpf writes)."""
    assert data[:8] == b'\x89PNG\r\n\x1a\n'
    p, idat, pal, trns = 8, [], None, None
    w = h = ct = bd = 0
    while p < len(data):
        n, typ = struct.unpack_from('>I4s', data, p)
        body = data[p + 8:p + 8 + n]
        if typ == b'IHDR':
            w, h, bd, ct, _, _, il = struct.unpack('>IIBBBBB', body)
            if bd != 8 or il:
                raise ValueError('png: bit depth %d interlace %d' % (bd, il))
        elif typ == b'PLTE':
            pal = body
        elif typ == b'tRNS':
            trns = body
        elif typ == b'IDAT':
            idat.append(body)
        p += 12 + n
    ch = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ct]
    raw = zlib.decompress(b''.join(idat))
    stride = w * ch
    out = bytearray(h * stride)
    prev = bytearray(stride)
    i = 0
    for y in range(h):
        f = raw[i]
        line = bytearray(raw[i + 1:i + 1 + stride])
        i += 1 + stride
        if f == 1:
            for x in range(ch, stride):
                line[x] = (line[x] + line[x - ch]) & 255
        elif f == 2:
            for x in range(stride):
                line[x] = (line[x] + prev[x]) & 255
        elif f == 3:
            for x in range(stride):
                a = line[x - ch] if x >= ch else 0
                line[x] = (line[x] + ((a + prev[x]) >> 1)) & 255
        elif f == 4:
            for x in range(stride):
                a = line[x - ch] if x >= ch else 0
                b = prev[x]
                c = prev[x - ch] if x >= ch else 0
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        out[y * stride:(y + 1) * stride] = line
        prev = line
    rgba = bytearray(w * h * 4)
    for k in range(w * h):
        if ct == 6:
            rgba[k * 4:k * 4 + 4] = out[k * 4:k * 4 + 4]
        elif ct == 2:
            rgba[k * 4:k * 4 + 3] = out[k * 3:k * 3 + 3]
            rgba[k * 4 + 3] = 255
        elif ct == 0:
            v = out[k]
            rgba[k * 4:k * 4 + 4] = bytes((v, v, v, 255))
        elif ct == 4:
            v = out[k * 2]
            rgba[k * 4:k * 4 + 4] = bytes((v, v, v, out[k * 2 + 1]))
        else:
            j = out[k]
            rgba[k * 4:k * 4 + 3] = pal[j * 3:j * 3 + 3]
            rgba[k * 4 + 3] = trns[j] if trns and j < len(trns) else 255
    return w, h, rgba


def png_encode(w, h, rgba):
    def chunk(t, b):
        return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b) & 0xFFFFFFFF)
    stride = w * 4
    raw = bytearray()
    prev = bytes(stride)
    for y in range(h):
        line = rgba[y * stride:(y + 1) * stride]
        sub = bytes((line[x] - (line[x - 4] if x >= 4 else 0)) & 255 for x in range(stride))
        up = bytes((line[x] - prev[x]) & 255 for x in range(stride))
        best = min(((0, bytes(line)), (1, sub), (2, up)), key=lambda c: sum(v if v < 128 else 256 - v for v in c[1]))
        raw.append(best[0])
        raw += best[1]
        prev = line
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(bytes(raw), 9)) + chunk(b'IEND', b''))


def box_down(w, h, rgba, cap):
    """Box-filter an RGBA image down by an integer factor until both sides are <= cap."""
    f = 1
    while w // f > cap or h // f > cap:
        f *= 2
    if f == 1:
        return w, h, rgba
    nw, nh = max(1, w // f), max(1, h // f)
    out = bytearray(nw * nh * 4)
    n = f * f
    for y in range(nh):
        for x in range(nw):
            acc = [0, 0, 0, 0]
            for yy in range(y * f, y * f + f):
                base = (yy * w + x * f) * 4
                for xx in range(f):
                    q = base + xx * 4
                    acc[0] += rgba[q]
                    acc[1] += rgba[q + 1]
                    acc[2] += rgba[q + 2]
                    acc[3] += rgba[q + 3]
            o = (y * nw + x) * 4
            out[o:o + 4] = bytes(a // n for a in acc)
    return nw, nh, out


# ---------------------------------------------------------------------------------------------------------------------
# glb
# ---------------------------------------------------------------------------------------------------------------------
def glb_path(entry):
    p = os.path.join(WORK, *entry.split('/')) + '.glb'
    if not os.path.exists(p):
        subprocess.run([VICERPF, 'convert', '--exe', GAME_EXE, P.GAME + '/' + entry, '-o', WORK], cwd=ROOT,
                       capture_output=True)
    return p if os.path.exists(p) else None


def glb_mesh(path, cid=''):
    """-> list of (tri verts [(x, y, z) game axes] x 3, uvs x 3, texture or None)."""
    raw = open(path, 'rb').read()
    clen = struct.unpack_from('<I', raw, 12)[0]
    j = json.loads(raw[20:20 + clen])
    bin_off = 20 + clen + 8

    def view(bv_i):
        bv = j['bufferViews'][bv_i]
        o = bin_off + bv.get('byteOffset', 0)
        return raw[o:o + bv['byteLength']], bv.get('byteStride', 0)

    def acc(i):
        a = j['accessors'][i]
        buf, stride = view(a['bufferView'])
        off = a.get('byteOffset', 0)
        comp = {5126: ('f', 4), 5125: ('I', 4), 5123: ('H', 2), 5121: ('B', 1)}[a['componentType']]
        n = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4}[a['type']]
        stride = stride or comp[1] * n
        fmt = '<%d%s' % (n, comp[0])
        return [struct.unpack_from(fmt, buf, off + k * stride) for k in range(a['count'])]

    textures = {}

    def texture(mat_i):
        if mat_i is None or mat_i in textures:
            return textures.get(mat_i)
        if (cid, mat_i) in PLAIN:  # a known untextured face (its texture is in another dictionary)
            textures[mat_i] = ('plain', PLAIN[(cid, mat_i)])
            return textures[mat_i]
        tex = None
        try:
            m = j['materials'][mat_i]
            ti = m['pbrMetallicRoughness']['baseColorTexture']['index']
            img = j['images'][j['textures'][ti]['source']]
            data, _ = view(img['bufferView'])
            w, h, rgba = png_decode(bytes(data))
            # tiny placeholders (the weapons' 4 x 4 black: their real textures live in other dictionaries) = none
            tex = box_down(w, h, rgba, TEX_MAX) if w > 8 and h > 8 else None
        except (KeyError, IndexError, ValueError, zlib.error):
            tex = None
        textures[mat_i] = tex
        return tex

    tris = []
    for node in j['nodes']:
        if 'mesh' not in node:
            continue
        for pr in j['meshes'][node['mesh']]['primitives']:
            if pr.get('mode', 4) != 4:
                continue
            pos = [(gx, -gz, gy) for gx, gy, gz in acc(pr['attributes']['POSITION'])]
            uv = acc(pr['attributes']['TEXCOORD_0']) if 'TEXCOORD_0' in pr['attributes'] else [(0.0, 0.0)] * len(pos)
            idx = [i[0] for i in acc(pr['indices'])] if 'indices' in pr else list(range(len(pos)))
            tex = texture(pr.get('material'))
            for k in range(0, len(idx) - 2, 3):
                a, b, c = idx[k], idx[k + 1], idx[k + 2]
                tris.append(((pos[a], pos[b], pos[c]), (uv[a], uv[b], uv[c]), tex))
    return tris


# ---------------------------------------------------------------------------------------------------------------------
# render
# ---------------------------------------------------------------------------------------------------------------------
AX = {'x': 0, 'y': 1, 'z': 2}


def axis(s):
    v = [0.0, 0.0, 0.0]
    v[AX[s[1]]] = -1.0 if s[0] == '-' else 1.0
    return v


def cross(a, b):
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def norm(a):
    n = math.sqrt(dot(a, a))
    return [a[0] / n, a[1] / n, a[2] / n] if n > 1e-12 else [0.0, 0.0, 0.0]


def view_basis(up, fwd, elev_deg, yaw_deg):
    """Screen basis (right, screen-up, toward-viewer) in model axes: the model's `up` is world up, `fwd` (nose / rise
    direction) points yaw_deg on screen (0 = right, 90 = straight up, i.e. away from the viewer), seen from elev_deg
    above the ground plane."""
    side = cross(fwd, up)  # fwd x up = the model's right when looking along fwd
    psi = math.radians(90.0 - yaw_deg)
    # ground-plane directions: screen-right (gr) and away-from-viewer (ga) as combinations of side / fwd
    gr = [side[k] * math.cos(psi) + fwd[k] * math.sin(psi) for k in range(3)]
    ga = [-side[k] * math.sin(psi) + fwd[k] * math.cos(psi) for k in range(3)]
    e = math.radians(elev_deg)
    s_up = [ga[k] * math.sin(e) + up[k] * math.cos(e) for k in range(3)]
    toward = [-ga[k] * math.cos(e) + up[k] * math.sin(e) for k in range(3)]
    return gr, s_up, toward


def sample(tex, u, v):
    if tex is None:
        return (178, 178, 180)
    if tex[0] == 'plain':
        return tex[1]
    w, h, px = tex
    x = int((u - math.floor(u)) * w) % w
    y = int((v - math.floor(v)) * h) % h
    q = (y * w + x) * 4
    return px[q], px[q + 1], px[q + 2]


LIGHT = norm([-0.45, 0.65, 0.62])  # in (right, up, toward) screen space: from the upper left, in front


def render(tris, basis, size):
    gr, su, tw = basis
    proj = []
    xs, ys = [], []
    for (p, uv, tex) in tris:
        q = [(dot(v, gr), dot(v, su), dot(v, tw)) for v in p]
        proj.append((q, uv, tex))
        for v in q:
            xs.append(v[0])
            ys.append(v[1])
    if not proj:
        return None
    x0, x1, y0, y1 = min(xs), max(xs), min(ys), max(ys)
    N = size * SS
    span = max(x1 - x0, y1 - y0, 1e-6)
    k = N * (1.0 - 2 * MARGIN) / span
    cx, cy = (x0 + x1) * 0.5, (y0 + y1) * 0.5
    zb = [-1e30] * (N * N)
    col = [None] * (N * N)
    for (q, uv, tex) in proj:
        sx = [N * 0.5 + (v[0] - cx) * k for v in q]
        sy = [N * 0.5 - (v[1] - cy) * k for v in q]
        sz = [v[2] for v in q]
        e1 = [q[1][i] - q[0][i] for i in range(3)]
        e2 = [q[2][i] - q[0][i] for i in range(3)]
        n = norm(cross(e1, e2))
        if n[2] < 0:
            n = [-n[0], -n[1], -n[2]]
        lam = max(0.0, dot(n, LIGHT))
        shade = 0.42 + 0.58 * lam
        area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0])
        if abs(area) < 1e-9:
            continue
        ix0, ix1 = max(0, int(math.floor(min(sx)))), min(N - 1, int(math.ceil(max(sx))))
        iy0, iy1 = max(0, int(math.floor(min(sy)))), min(N - 1, int(math.ceil(max(sy))))
        inv = 1.0 / area
        for y in range(iy0, iy1 + 1):
            py = y + 0.5
            for x in range(ix0, ix1 + 1):
                px = x + 0.5
                w0 = ((sx[1] - px) * (sy[2] - py) - (sx[2] - px) * (sy[1] - py)) * inv
                w1 = ((sx[2] - px) * (sy[0] - py) - (sx[0] - px) * (sy[2] - py)) * inv
                w2 = 1.0 - w0 - w1
                if w0 < 0 or w1 < 0 or w2 < 0:
                    continue
                z = w0 * sz[0] + w1 * sz[1] + w2 * sz[2]
                i = y * N + x
                if z <= zb[i]:
                    continue
                zb[i] = z
                u = w0 * uv[0][0] + w1 * uv[1][0] + w2 * uv[2][0]
                v = w0 * uv[0][1] + w1 * uv[1][1] + w2 * uv[2][1]
                r, g, b = sample(tex, u, v)
                col[i] = (r * shade, g * shade, b * shade)
    # exposure: the covered pixels' mean luminance toward EXPOSE
    lums = [0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2] for c in col if c is not None]
    gain = min(3.0, max(0.8, EXPOSE * 255.0 / (sum(lums) / len(lums)))) if lums else 1.0
    # downsample + style
    out = bytearray(size * size * 4)
    cov = [0.0] * (size * size)
    for y in range(size):
        for x in range(size):
            acc = [0.0, 0.0, 0.0]
            hit = 0
            for yy in range(y * SS, y * SS + SS):
                for xx in range(x * SS, x * SS + SS):
                    c = col[yy * N + xx]
                    if c is not None:
                        acc[0] += c[0]
                        acc[1] += c[1]
                        acc[2] += c[2]
                        hit += 1
            if not hit:
                continue
            r, g, b = (min(1.0, a / hit / 255.0 * gain) for a in acc)
            lum = 0.299 * r + 0.587 * g + 0.114 * b
            r, g, b = (lum + (c - lum) * SAT for c in (r, g, b))
            r, g, b = (LIFT + c * (1.0 - LIFT) for c in (r, g, b))
            a = hit / (SS * SS)
            cov[y * size + x] = a
            o = (y * size + x) * 4
            out[o:o + 4] = bytes((int(min(1, r) * 255 + 0.5), int(min(1, g) * 255 + 0.5), int(min(1, b) * 255 + 0.5),
                                  int(a * 255 + 0.5)))
    # rim: a soft dark edge just outside the silhouette (max coverage of the 8 neighbours, minus own)
    rim = bytearray(out)
    for y in range(size):
        for x in range(size):
            i = y * size + x
            m = 0.0
            for dy in (-1, 0, 1):
                for dx in (-1, 0, 1):
                    xx, yy = x + dx, y + dy
                    if 0 <= xx < size and 0 <= yy < size:
                        m = max(m, cov[yy * size + xx] * (0.7 if dx and dy else 1.0))
            ra = max(0.0, m - cov[i]) * 0.55
            if ra <= 0.0:
                continue
            o = i * 4
            a0 = out[o + 3] / 255.0
            a = a0 + ra * (1.0 - a0)
            for c in range(3):  # straight alpha: blend the rim colour (0.08) under the pixel
                rim[o + c] = int((out[o + c] * a0 + 20 * ra * (1.0 - a0)) / a + 0.5) if a > 0 else 0
            rim[o + 3] = int(a * 255 + 0.5)
    return rim


# ---------------------------------------------------------------------------------------------------------------------
# catalogue
# ---------------------------------------------------------------------------------------------------------------------
def items():
    out = []
    for r in json.load(open(BOARDS_JSON, encoding='utf-8'))['accepted']:
        out.append(('board', r['id'], r['display'], r['group'], r['entry'], axis(r['up']), axis(r['nose'])))
    for r in json.load(open(RAMPS_JSON, encoding='utf-8'))['accepted']:
        fwd = [0.0, 0.0, 0.0]
        fwd[r['fwd_axis']] = float(r['fwd_sign'])
        out.append(('ramp', r['id'], r['display'], r['group'], r['entry'], [0.0, 0.0, 1.0], fwd))
    return out


def sheet(images, path):
    """Contact sheet: each image over the card's slot body colour (rgb(61,61,59) at 45 % over a dark scene) with its
    label row baked as plain pixels left out (labels are in index.txt)."""
    cols = 8
    cell = SIZE + 16
    rows = (len(images) + cols - 1) // cols
    W, H = cols * cell, rows * cell
    bg = (25, 27, 22)  # body over the capture's dark scene, as the card harness composites
    px = bytearray(bytes(bg + (255,)) * (W * H))
    for n, (_, rgba) in enumerate(images):
        ox, oy = (n % cols) * cell + 8, (n // cols) * cell + 8
        for y in range(SIZE):
            for x in range(SIZE):
                s = (y * SIZE + x) * 4
                a = rgba[s + 3] / 255.0
                d = ((oy + y) * W + ox + x) * 4
                for c in range(3):
                    px[d + c] = int(rgba[s + c] * a + px[d + c] * (1 - a) + 0.5)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, 'wb').write(png_encode(W, H, px))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--header', default=OUT_HDR)
    ap.add_argument('--bin', default=OUT_BIN)
    ap.add_argument('--sheet', default=OUT_SHEET)
    ap.add_argument('--only', default='')
    a = ap.parse_args()
    only = set(a.only.split(',')) if a.only else None
    os.makedirs(OUT_DIR, exist_ok=True)
    done = []
    todo = list(items())
    for n, (kind, cid, disp, group, entry, up, fwd) in enumerate(todo):
        P.progress(n, len(todo), '%s %s (%d / %d)' % (kind, cid, n + 1, len(todo)), 0, 95)
        if only and cid not in only:
            continue
        t0 = time.time()
        p = glb_path(entry)
        if not p:
            print('%-5s %-14s NO GLB (%s)' % (kind, cid, entry))
            continue
        tris = glb_mesh(p, cid)
        elev, yaw = VIEW.get(group, (35.0, 30.0))
        rgba = render(tris, view_basis(up, fwd, elev, yaw), SIZE)
        png = png_encode(SIZE, SIZE, rgba)
        name = '%s_%s.png' % (kind, cid)
        open(os.path.join(OUT_DIR, name), 'wb').write(png)
        done.append(((kind, cid, disp, group, len(tris), len(png)), rgba))
        print('%-5s %-14s %-8s %6d tris  view %4.0f/%4.0f  png %5d B  %.1f s' % (kind, cid, group, len(tris), elev, yaw,
                                                                            len(png), time.time() - t0))
    if only:
        sheet(done, a.sheet.replace('.png', '_partial.png'))
        return 0
    sheet(done, a.sheet)
    # header: the PNG bytes (WIC decodes them on the overlay's window thread)
    hdr = ['// GENERATED by tools/gen/gen_skate_previews.py (%s). Do not edit: rerun the generator.' %
           time.strftime('%Y-%m-%d %H:%M'),
           '// 2026-12-09 preview: card thumbnails of every board / ramp model, rendered offline from each model\'s own',
           '// drawable + diffuse texture (GTA VI 1.0.2.1; game-derived images). %d x %d straight-alpha RGBA PNG each.' % (SIZE, SIZE),
           '// key = "board:<id>" / "ramp:<id>" (board::model_id / ramps::model_id). The plain skateboard has none (the',
           '// card\'s drawn icon is used).',
           '#pragma once', '', '#include <cstdint>', '', 'namespace preview_data {', '',
           'struct Image {', '    const char* key;', '    const unsigned char* png;', '    uint32_t len;', '};', '']
    total = 0
    for (kind, cid, disp, group, nt, n), _ in done:
        data = open(os.path.join(OUT_DIR, '%s_%s.png' % (kind, cid)), 'rb').read()
        total += len(data)
        hdr.append('// %s (%s, %s): %d triangles' % (disp, kind, group, nt))
        hdr.append('inline constexpr unsigned char k_%s_%s[%d] = {' % (kind, cid, len(data)))
        for i in range(0, len(data), 32):
            hdr.append('    ' + ','.join(str(b) for b in data[i:i + 32]) + ',')
        hdr.append('};')
    hdr.append('')
    hdr.append('inline constexpr int kSize = %d;' % SIZE)
    hdr.append('inline constexpr Image kImages[] = {')
    for (kind, cid, *_), _ in done:
        hdr.append('    {"%s:%s", k_%s_%s, static_cast<uint32_t>(sizeof(k_%s_%s))},' % (kind, cid, kind, cid, kind, cid))
    hdr.append('};')
    hdr.append('')
    hdr.append('}  // namespace preview_data')
    open(a.header, 'w', encoding='utf-8', newline='\n').write('\n'.join(hdr) + '\n')
    # 2026-12-09 runtime-data: the file the plugin loads (same images, same order as kImages)
    w = DF.Writer()
    for (kind, cid, *_), _ in done:
        data = open(os.path.join(OUT_DIR, '%s_%s.png' % (kind, cid)), 'rb').read()
        w.str('%s:%s' % (kind, cid))
        w.u32(len(data))
        w.raw(data)
    nbin = DF.write_file(a.bin, b'SKPV', len(done), w.b, GAME_EXE)
    print('wrote %d images (%d PNG bytes) -> %s (%d bytes), %s, %s' % (len(done), total, a.bin, nbin, a.header,
                                                                       a.sheet))
    return 0


if __name__ == '__main__':
    sys.exit(main())
