"""Set the approach and release shots for the moving vehicle grab."""
from _camera_profile import main, number, shots


def apply(db):
    camera = shots(db)
    for prefix in ('skitching', 'high_skitching'):
        for side, sign in (('', 0), ('_left', -1), ('_right', 1)):
            fields = camera[prefix + side]['fields']
            # Travel follows the car even if the deck is riding switch.
            number(fields, 'OptionCompassNorth', 7, 'Iris::CompassNorthID')
            if sign:
                number(fields, 'PositionHeading', 178 * sign)
                number(fields, 'FramingYaw', -5 * sign)
                number(fields, 'PositionElevation', 30)
                number(fields, 'PositionDistance', 3.2)
                number(fields, 'FramingPitch', -5)


if __name__ == '__main__':
    main('skitch-camera', apply)
