"""Synthetic fixtures for the opt-in board. No game files or VISE checkout needed."""
import io
import json
from pathlib import Path
import struct
import sys
import unittest

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools/skate3'))
import retail_board as board


def fixture(bad_index=False):
    data = bytearray()
    doc = dict(bufferViews=[], accessors=[], images=[], textures=[], materials=[])
    primitives = []

    def store(payload):
        data.extend(bytes(-len(data) % 4))
        doc['bufferViews'].append(dict(buffer=0, byteOffset=len(data), byteLength=len(payload)))
        data.extend(payload)
        return len(doc['bufferViews']) - 1

    def attribute(values, shape):
        indices = shape == 'SCALAR'
        block = np.array(values, dtype='<u4' if indices else '<f4')
        doc['accessors'].append(dict(bufferView=store(block.tobytes()), type=shape,
                                     count=len(values), componentType=5125 if indices else 5126))
        return len(doc['accessors']) - 1

    def texture(color, side):
        with io.BytesIO() as buf:
            Image.new('RGBA', (side, side), color).save(buf, format='PNG')
            doc['images'].append(dict(bufferView=store(buf.getvalue())))
        doc['textures'].append(dict(source=len(doc['images']) - 1))
        return dict(index=len(doc['textures']) - 1)

    for name, height, side, color in [('Wheel', 0., 128, 'white'), ('Truck', .04, 128, 'gray'),
                                      ('Board', .09, 512, 'blue')]:
        pbr = dict(roughnessFactor=.5, metallicFactor=.2, baseColorTexture=texture(color, side))
        doc['materials'].append(dict(name='Retail_Skate' + name, pbrMetallicRoughness=pbr,
                                     normalTexture=texture((128, 128, 255), side // 2)))
        xyz = [[-.1, height, -.4], [0, height, .4], [.1, height, -.4]]
        a = dict(POSITION=attribute(xyz, 'VEC3'), NORMAL=attribute([[0, 1, 0]] * 3, 'VEC3'),
                 TEXCOORD_0=attribute([[0, 0], [.5, 1], [1, 0]], 'VEC2'))
        indices = attribute([0, 1, 3 if bad_index else 2], 'SCALAR')
        primitives.append(dict(material=len(primitives), attributes=a, indices=indices))
    doc['meshes'] = [dict(primitives=primitives)]
    meta = json.dumps(doc).encode()
    meta += b' ' * (-len(meta) % 4)
    head = struct.pack('<4s3I4s', b'glTF', 2, 28 + len(meta) + len(data), len(meta), b'JSON')
    return head + meta + struct.pack('<I4s', len(data), b'BIN\0') + data


class RetailBoardTest(unittest.TestCase):
    def test_graphics_pages_preserve_flags_and_payload(self):
        for size, padded in [(16, 16), (65536, 65536), (65552, 131072), (252720, 262144)]:
            data = struct.pack('<4I', board.dw.RSC8, 0x1fb1, 32 | 11, size | 1) + b'x' * (32 + size)
            result = board.align_graphics(data)
            self.assertEqual(struct.unpack_from('<I', result, 12)[0], padded | 1)
            self.assertEqual(result[:12], data[:12])
            self.assertEqual(result[16:], data[16:] + bytes(padded - size))
            self.assertEqual(result, board.align_graphics(result))
            with self.assertRaises(ValueError):
                board.align_graphics(data[:-1])

    def test_reordered_parts_keep_contact_and_uvs(self):
        skater = board.Skater(fixture())
        mesh, maps = board.assemble(skater, (-1, -.125, -1), (1, .2, 1))
        self.assertAlmostEqual(mesh.bounds()[0][1], -.125)
        self.assertAlmostEqual(mesh.bounds()[1][1], -.035)
        self.assertEqual(mesh.tris, [(0, 1, 2), (3, 4, 5), (6, 7, 8)])
        for i, color in enumerate([(0, 0, 255), (128, 128, 128), (255, 255, 255)]):
            for u, v in mesh.uv[i * 3:i * 3 + 3]:
                self.assertEqual(tuple(maps['color'][int(v * 1024), int(u * 1024)]), color)

    def test_invalid_inputs(self):
        with self.assertRaisesRegex(ValueError, 'Invalid geometry'):
            board.assemble(board.Skater(fixture(True)), (-1, -1, -1), (1, 1, 1))
        with self.assertRaisesRegex(ValueError, 'Missing Retail_SkateWheel'):
            board.Skater(fixture().replace(b'Retail_SkateWheel', b'Retail_OtherWheel'))
        with self.assertRaisesRegex(ValueError, 'GLB'):
            board.Skater(fixture()[:-1])


if __name__ == '__main__':
    unittest.main()
