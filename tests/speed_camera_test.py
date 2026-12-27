"""Test the turn graph and speed-shake conversion without any game data."""
import copy
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools' / 'skate3'))
import speed_camera as speed


def ref(key):
    data = struct.pack('>3Q', 1, speed.identity(key), 0)
    return {'type': 'Attrib::RefSpec', 'data': data.hex().upper()}


def shot(name, **fields):
    fields['CollectionName'] = {'data': name}
    return {'class': 'camera_shots', 'fields': fields, 'key': name}


class SpeedCameraTest(unittest.TestCase):
    def test_turn_preserves_slow_leaves_and_steering(self):
        entries = []
        for grade in ('flat', 'up', 'down'):
            chase = 'chase_' + grade
            entries.append(shot(f'bl_{chase}', BlendShot1=ref(f'bl_{chase}_slow'),
                                BlendShot2=ref(f'bl_{chase}_fast')))
            entries.append(shot(f'bl_turning_{grade}_slow', BlendShot1=ref(f'{chase}_slow_right'),
                                BlendShot2=ref(f'{chase}_slow_left')))
            for side in ('left', 'right'):
                for level in ('slow', 'fast'):
                    values = dict.fromkeys(speed.LIFT, level)
                    entries.append(shot(f'{chase}_{level}_{side}', FramingYaw=side + level, **values))
        db = {'collections': entries}
        speed.turn_blends(db, speed.shots(db))
        once = copy.deepcopy(db)
        speed.turn_blends(db, speed.shots(db))
        self.assertEqual(db, once)
        views = speed.shots(db)
        for grade in ('flat', 'up', 'down'):
            steering = views[f'bl_turning_{grade}_slow']['fields']
            for slot, side in enumerate(('right', 'left'), 1):
                corner = f'corner_{grade}_{side}'
                slow = f'chase_{grade}_slow_{side}'
                self.assertEqual(steering[f'BlendShot{slot}'], ref('bl_' + corner))
                blend = views['bl_' + corner]['fields']
                self.assertEqual(blend['BlendShot1'], ref(slow))
                self.assertEqual(blend['BlendShot2'], ref(corner))
                self.assertEqual(views[slow]['fields']['FramingPitch'], 'slow')
                self.assertEqual(views[corner]['fields']['FramingPitch'], 'fast')
                self.assertEqual(views[corner]['fields']['FramingYaw'], side + 'slow')

    def test_shake_is_idempotent(self):
        fields = {'AmplitudeCurve': {'data': struct.pack('>16f', *range(16)).hex()}}
        for name, value in [('AmplitudeMin', 0.3), ('AmplitudeMax', 6.0)]:
            fields[name] = {'type': 'EA::Reflection::Float', 'data': struct.pack('>f', value).hex()}
        speed.reduce_shake(fields)
        once = copy.deepcopy(fields)
        speed.reduce_shake(fields)
        self.assertEqual(fields, once)
        self.assertAlmostEqual(struct.unpack('>f', bytes.fromhex(fields['AmplitudeMax']['data']))[0], 1.2)
        curve = struct.unpack('>16f', bytes.fromhex(fields['AmplitudeCurve']['data']))
        self.assertAlmostEqual(curve[9] * 0.9, 9 * 5.7)


if __name__ == '__main__':
    unittest.main()
