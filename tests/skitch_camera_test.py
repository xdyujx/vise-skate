"""Exercise the low and high vehicle-grab shots without the game."""
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools' / 'skate3'))
from skitch_camera import apply


class SkitchCameraTest(unittest.TestCase):
    def test_side_shots_are_mirrored(self):
        collection = []
        for name in ('skitching', 'high_skitching'):
            for side in ('', '_left', '_right'):
                fields = {'OptionCompassNorth': {'type': 'Iris::CompassNorthID', 'data': '00000000'}}
                if side:
                    for key in ('PositionElevation', 'PositionDistance', 'PositionHeading', 'FramingYaw', 'FramingPitch'):
                        fields[key] = {'type': 'EA::Reflection::Float', 'data': '00000000'}
                collection.append({'key': name + side, 'fields': fields, 'class': 'camera_shots'})
        apply({'collections': collection})
        for i in (0, 3):
            for entry in collection[i:i+3]:
                self.assertEqual(entry['fields']['OptionCompassNorth']['data'], '00000007')
            for key, sign in [('FramingYaw', -1), ('PositionHeading', -1), ('PositionDistance', 1)]:
                left, right = [struct.unpack('>f', bytes.fromhex(row['fields'][key]['data']))[0]
                               for row in collection[i+1:i+3]]
                self.assertNotEqual(left, 0)
                self.assertEqual(left, sign * right)


if __name__ == '__main__':
    unittest.main()
