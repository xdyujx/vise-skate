"""Build the optional board from the player's converted Skate 3 assets.

Use the same axes and wheel contact as the regular board. Keep the donor intact
so setup can be rerun and install.ps1 -StockBoard can restore it.
"""
import argparse
import hashlib
import io
import json
from pathlib import Path
import struct
import sys
import tempfile

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent / 'vise_stream_prop'))
import drawable_write as dw
from mesh import Mesh
import zdr

MODEL = 'mint_skateboards_dsp_01a.zdr'
BUMP = 0x1E77BF4C
ATLAS = 1024
# Material, placement, padded region dimensions and native diffuse size.
PARTS = [('Board', 0, 0, 640, 1024, 512),
         ('Truck', 640, 0, 384, 512, 128),
         ('Wheel', 640, 512, 384, 512, 128)]


def sha(data):
    return hashlib.sha256(data).hexdigest()


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


class Skater:
    """Only the packed accessors and embedded PNGs emitted by the pinned exporter."""
    def __init__(self, data):
        magic, version, length, size, kind = struct.unpack_from('<4s3I4s', data)
        require((magic, version, length, kind) == (b'glTF', 2, len(data), b'JSON'),
                'Expected a GLB 2.0 skater')
        self.doc = json.loads(data[20:20 + size])
        n, tag = struct.unpack_from('<I4s', data, 20 + size)
        self.blob = memoryview(data)[28 + size:]
        require(tag == b'BIN\0' and n == len(self.blob), 'Invalid GLB binary chunk')
        self.parts = {}
        for mesh in self.doc['meshes']:
            for p in mesh['primitives']:
                if 'material' not in p:
                    continue
                mat = self.doc['materials'][p['material']]
                for part, *_ in PARTS:
                    if mat.get('name') == 'Retail_Skate' + part:
                        require(part not in self.parts, 'Duplicate ' + part)
                        self.parts[part] = (p, mat)
        for part, *_ in PARTS:
            require(part in self.parts, 'Missing Retail_Skate' + part + ' in skater.glb')

    def view(self, i):
        v = self.doc['bufferViews'][i]
        start = v.get('byteOffset', 0)
        end = start + v['byteLength']
        require(v['buffer'] == 0 and not v.get('byteStride') and 0 <= start <= end <= len(self.blob),
                'Invalid or interleaved buffer view')
        return self.blob[start:end]

    def read(self, index, shape):
        a = self.doc['accessors'][index]
        fmt, cols, code = {'SCALAR': ('<u4', 1, 5125), 'VEC2': ('<f4', 2, 5126),
                           'VEC3': ('<f4', 3, 5126)}[shape]
        require(a['type'] == shape and a['componentType'] == code and
                not a.get('byteOffset') and 'sparse' not in a, 'Unsupported GLB accessor')
        return np.frombuffer(self.view(a['bufferView']), fmt).reshape(a['count'], cols)

    def image(self, slot):
        index = self.doc['textures'][slot['index']]['source']
        image = self.doc['images'][index]
        with Image.open(io.BytesIO(self.view(image['bufferView'])), formats=['PNG']) as im:
            return im.copy()

    def positions(self, part):
        return self.read(self.parts[part][0]['attributes']['POSITION'], 'VEC3')


def pixels(skater, mat, side):
    surface = mat['pbrMetallicRoughness']
    color = np.asarray(skater.image(surface['baseColorTexture']).convert('RGBA'))
    require(color.shape == (side, side, 4), 'Unexpected retail texture size')
    normal = skater.image(mat['normalTexture']).convert('RGB')
    # Preserve the opaque albedo. Approximate the donor shader's specular
    # channels using the embedded mask and the glTF material parameters.
    spec = np.empty((side, side, 3), dtype=np.uint8)
    spec[:, :, 0] = np.clip(18 + 122 * surface['metallicFactor'] + color[:, :, 3] * .28, 0, 255)
    spec[:, :, 1] = round(255 * (1 - surface['roughnessFactor']))
    spec[:, :, 2] = round(255 * surface['metallicFactor'])
    return {'color': color[:, :, :3], 'spec': spec,
            'normal': np.asarray(normal.resize((side, side), Image.Resampling.BILINEAR))}


def assemble(skater, lo, hi):
    # All retail meshes share their bind frame (+Y up, +Z along the deck).
    origin = [(lo[0] + hi[0]) / 2, lo[1] - float(skater.positions('Wheel')[:, 1].min()),
              (lo[2] + hi[2]) / 2]
    mesh = Mesh()
    maps = {k: np.empty((ATLAS, ATLAS, 3), dtype=np.uint8) for k in ('color', 'normal', 'spec')}
    for part, x, y, width, height, side in PARTS:
        p, mat = skater.parts[part]
        dx, dy = (width - side) // 2, (height - side) // 2
        # Extend edge texels through the gutter to keep mips from bleeding.
        for key, image in pixels(skater, mat, side).items():
            maps[key][y:y + height, x:x + width] = np.pad(
                image, ((dy, dy), (dx, dx), (0, 0)), mode='edge')
        pos = skater.positions(part)
        norm = skater.read(p['attributes']['NORMAL'], 'VEC3')
        uv = skater.read(p['attributes']['TEXCOORD_0'], 'VEC2')
        tri = skater.read(p['indices'], 'SCALAR').reshape(-1, 3)
        require(p.get('mode', 4) == 4 and len(pos) == len(norm) == len(uv) and
                len(tri) and tri.max() < len(pos) and uv.min() >= 0 and uv.max() <= 1 and
                np.isfinite(pos).all() and np.isfinite(norm).all() and
                np.min(np.linalg.norm(norm, axis=1)) > .9, 'Invalid geometry for ' + part)
        start = len(mesh.pos)
        coords = (uv * side + [x + dx, y + dy]) / ATLAS
        for v, n, t in zip(pos.astype(float) + origin, norm, coords):
            mesh.vert(v.tolist(), n.tolist(), t.tolist())
        mesh.tris.extend(map(tuple, (tri + start).tolist()))
    require(len(mesh.pos) <= 65535 and len(mesh.tris) <= 65535, 'Board exceeds 16-bit indices')
    return mesh, maps


def parse(data):
    sig, _, system, graphics = struct.unpack_from('<4I', data)
    size = system & 0x7ffffff0
    require(sig == dw.RSC8 and 16 + size + (graphics & 0xfffffff0) == len(data),
            'Expected an uncompressed, complete RSC8 model')
    r = zdr.Resource(data[16:], size)
    dr = zdr.Drawable(r)
    require(dr.shader_count > 1 and all(lod and lod[0].shaders[1:2] == [1] for lod in dr.lods),
            'Unexpected skateboard shader layout')
    return r, dr, dw.texture_records(r, r.sp(r.sp(dr.group + 16) + 8))


def align_graphics(data):
    """Match VISE stream-prop's page rule for a board with a large graphics section."""
    result = bytearray(data)
    system, graphics = struct.unpack_from('<II', data, 8)
    size = graphics & 0xfffffff0
    require(0 < (system & 0x7ffffff0) <= 65536 and
            len(data) == 16 + (system & 0x7ffffff0) + size, 'Unexpected board sections')
    if size > 65536:
        padded = size + (-size % 65536)
        result.extend(bytes(padded - size))
        struct.pack_into('<I', result, 12, padded | (graphics & 15))
    return result


def add_texture(game, stage, key, template, image):
    import dgtex
    import ttpf

    path = game / 'data/ttdb/props' / f'ttdb_props_{template & 3}_3.ttpf'
    pool = ttpf.read_pool_directory(path)
    rel = dgtex.pool_rel_from_path(path)
    require(template in pool['index_of'], f'Missing {key} template in {path}')
    rec = pool['records'][pool['index_of'][template]]
    info = ttpf.descriptor_fields(rec)
    require(info['width'] == info['height'] == ATLAS and
            info['format'] == (72 if key == 'color' else 71), 'Unexpected texture template')
    tile = ttpf.tile_for_mode(info['mode'])
    stem = 's3_fleet_retail_' + key
    png = stage / (stem + '.png')
    Image.fromarray(image).save(png)
    *_, raw, layout = ttpf.encode_png(png, info['format'], info['mips'], tile, normal_map=key == 'normal')
    pieces = ttpf.template_pieces(pool, rec, len(raw)) or ttpf.level_pieces(layout)
    _, tid, name_hash = dgtex.allocate_add_name(stem, pool, rel)
    dg = stage / (stem + '.dgtex')
    dgtex.write_dgtex(dg, action=dgtex.ADD, key=tid, record=rec, align=tile,
                      pool_rel=rel, data=raw, pieces=pieces)
    check = dgtex.read_dgtex(dg)
    require(check['action'] == dgtex.ADD and check['data'] == raw and
            check['key'] == tid and tid not in pool['index_of'], 'Invalid added texture')
    return tid, name_hash, {'file': dg.name, 'sha': sha(dg.read_bytes())}


def build(game, source, donor, stage):
    _, old, _ = parse(donor)
    mesh, maps = assemble(Skater(source), old.bmin, old.bmax)
    system, graphics = struct.unpack_from('<II', donor, 8)
    # Use one shader on every LOD so switching distance cannot bring back the rack.
    model = align_graphics(dw.transplant(donor[16:], system, graphics, [mesh], 1, None))
    r, dr, slots = parse(model)
    require(abs(dr.bmin[1] - old.bmin[1]) < 1e-6, 'Wheel contact changed')
    records = {}
    for key, slot in [('color', dw.DIFFUSE_TEX), ('normal', BUMP), ('spec', dw.SPECULAR_TEX)]:
        ptr = slots.get(slot)
        require(ptr and zdr.u32(r.sys, ptr - 16) == 6 and zdr.u32(r.sys, ptr - 4) == 0,
                'Unexpected texture reference for ' + key)
        tid, nh, records[key] = add_texture(game, stage, key, zdr.u64(r.sys, ptr + 8), maps[key])
        struct.pack_into('<I', model, 16 + ptr - 8, nh)
        struct.pack_into('<Q', model, 16 + ptr + 8, tid)
    for lod in dr.lods:
        for i, g in enumerate(lod[0].geometries):
            count = zdr.clusters(r, g)[0][2]
            require(count == (len(mesh.tris) if i == 1 else 1), 'Unexpected LOD triangle count')
    (stage / MODEL).write_bytes(model)
    manifest = dict(original=sha(donor), model=sha(model), textures=records)
    (stage / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    return [MODEL, *(item['file'] for item in records.values()), 'manifest.json']


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--game', required=True, type=Path, help='GTA VI game folder')
    parser.add_argument('--skate-data', required=True, type=Path, help='Converted SkateDataDir')
    parser.add_argument('--texture-tools', required=True, type=Path, help='VISE v0.9.8 scripts/stream-texture')
    parser.add_argument('--generated', type=Path, default=Path(__file__).resolve().parents[2] / 'generated')
    args = parser.parse_args()
    for module in ('dgtex.py', 'ttpf.py'):
        require((args.texture_tools / module).is_file(), f'Missing {module} in --texture-tools')
    sys.path.insert(0, str(args.texture_tools.resolve()))
    donor = args.generated / 'mods/stream/vise_skate' / MODEL
    require(donor.is_file(), 'Run setup first to generate ' + MODEL)
    source = args.skate_data / 'assets/private/skater.glb'
    dest = args.generated / 'retail-board'
    with tempfile.TemporaryDirectory(dir=args.generated, prefix='retail-') as tmp:
        stage = Path(tmp)
        names = build(args.game.resolve(), source.read_bytes(), donor.read_bytes(), stage)
        dest.mkdir(exist_ok=True)
        # Publish the manifest last. Mixed or interrupted copies fail the installer's hashes.
        for name in names:
            (stage / name).replace(dest / name)
    print(f'Prepared {dest}. Run install.ps1 -RetailBoard to install.')


if __name__ == '__main__':
    try:
        main()
    except (ValueError, KeyError, OSError, struct.error, IndexError) as exc:
        sys.exit(f'Board conversion failed: {exc}')
