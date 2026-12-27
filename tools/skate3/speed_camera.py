"""Reduce speed shake and use the same camera lift through hard turns."""
import copy
import hashlib
import json
import math
from pathlib import Path
import runpy
import struct

from _camera_profile import main, number, shots

# RefSpec uses the same lookup8 name IDs as the audio converter.
identity = runpy.run_path(str(Path(__file__).with_name('prepare-audio-tuning.py')))['identity']
LIFT = ('PositionElevation', 'FramingPitch', 'SmoothingElevation',
        'SmoothingPitch', 'PositionDistance')


def reduce_shake(fields):
    def read(key):
        return struct.unpack('>f', bytes.fromhex(fields[key]['data']))[0]

    low, high = read('AmplitudeMin'), read('AmplitudeMax')
    if math.isclose(high, 1.2, abs_tol=1e-6):
        return
    if not (math.isclose(low, 0.3, abs_tol=1e-6) and high == 6.0):
        raise ValueError('Unrecognized shake range. Keep a copy of custom settings.')
    curve = fields['AmplitudeCurve']
    values = list(struct.unpack('>16f', bytes.fromhex(curve['data'])))
    # Preserve the low-speed Y tangent as we shorten the output range.
    values[9] *= (6.0 - 0.3) / (1.2 - 0.3)
    curve['data'] = struct.pack('>16f', *values).hex().upper()
    number(fields, 'AmplitudeMax', 1.2)


def blend_field(fields, slot, expected, target):
    ref = fields[f'BlendShot{slot}']
    data = bytes.fromhex(ref['data'])
    if ref['type'] != 'Attrib::RefSpec' or len(data) != 24:
        raise ValueError('Invalid camera reference')
    old = struct.unpack_from('>Q', data, 8)[0]
    if old not in (identity(expected), identity(target)):
        raise ValueError(f'Unexpected branch for {expected}')
    ref['data'] = (data[:8] + struct.pack('>Q', identity(target)) + data[16:]).hex().upper()


def turn_blends(db, camera):
    # The turning graph bypasses the chase speed blends. Its two leaves
    # are shared with slow chase. Keep those intact and put a speed blend
    # below each existing steering branch, with a private fast leaf.
    def clone(key, name):
        entry = copy.deepcopy(camera[key])
        entry['key'] = name
        entry['fields']['CollectionName']['data'] = name
        entry['source'] = 'local-turn-camera'
        return entry

    def append(entry):
        name = entry['key']
        fields = json.dumps(entry['fields'], sort_keys=True).encode()
        entry['sha256'] = hashlib.sha256(fields).hexdigest()
        if name in camera:
            if camera[name] != entry:
                raise ValueError(f'Conflicting custom shot {name}')
            return
        camera[name] = entry
        db['collections'].append(entry)

    for grade in ('flat', 'down', 'up'):
        steering = camera[f'bl_turning_{grade}_slow']['fields']
        for slot, side in enumerate(('right', 'left'), 1):
            slow = f'chase_{grade}_slow_{side}'
            fast = camera[f'chase_{grade}_fast_{side}']['fields']
            name = f'corner_{grade}_{side}'
            corner = clone(slow, name)
            for key in LIFT:
                corner['fields'][key] = copy.deepcopy(fast[key])
            append(corner)

            blend = clone(f'bl_chase_{grade}', f'bl_{name}')
            blend_field(blend['fields'], 1, f'bl_chase_{grade}_slow', slow)
            blend_field(blend['fields'], 2, f'bl_chase_{grade}_fast', name)
            append(blend)
            blend_field(steering, slot, slow, blend['key'])


def apply(db):
    entries = {(x['class'], x['key']): x['fields'] for x in db['collections']}
    reduce_shake(entries['camera_shake', 'default'])
    # This limit belongs to the camera anchor. Board speed stays unchanged.
    number(entries['camera', 'subject_tracker'], 'SubjectTrackerMaxSpeed', 96)
    camera = shots(db)
    # Keep the stock 2.5 m arm. The flat shot settles near 21.5 degrees
    # down after composition and the grade shots retain their own pitch.
    for grade, elevation in (('flat', 37.930588), ('down', 29.356173), ('up', 50.913185)):
        for side in (('', '_left', '_right') if grade == 'flat' else ('_left', '_right')):
            fields = camera[f'chase_{grade}_fast{side}']['fields']
            number(fields, 'PositionElevation', elevation)
            number(fields, 'FramingPitch', 3.5)
            number(fields, 'SmoothingPitch', 0.78)
            number(fields, 'SmoothingElevation', 0.86)
    turn_blends(db, camera)


if __name__ == '__main__':
    main('speed-camera', apply)
