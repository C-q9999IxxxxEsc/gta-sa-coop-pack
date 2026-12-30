"""Synthetic legacy RIDELOGC bytes for importer tests, independent of the live planner."""
from struct import pack


# Two cars, one road segment, one prediction and one rejected trajectory.
AXES = (1, 0, 0, 0, 1, 0, 0, 0, 1)
ROAD = (pack('<I3f?f?I7f', 0, 0, 1000, 0, True, 0, True, 12, *([0] * 7))
        + pack('<II3fI', 2, 1, 0, 0, 0, 1)
        + pack('<I3fi3f?', 2, 0, 100, 0, 12, 100, 0, 1, False)
        + pack('<I3fI', 2, 0, 100, 0, 0))
SETTINGS = pack('<?If21f???8f', False, 75, 18, 1.85, 56, 6.5, 2, 3, .2, 100, 1.85, .1, 25,
                11.5, 11.5, 9.5, 14, 9, .15, .4, 12, .8, 1.05, 3.8, False, True, True,
                3, .03, .25, .55, 4.5, .025, 4, 7.25)
PREDICTION = (pack('<IBiiIBfI', 1, 0, 22, 445, 1, 0, 1, 2)
              + pack('<4f20x4f20x', 0, 0, 25, 1, 1, 0, 29, 1))
FALLBACK = (pack('<BiIiii3f', 1, 0, 1, 0, 0, 0, 1e6, 0, 0)
            + pack('<iiB3fiI5fiB8fI', 0, 0, 0, 0, 0, 0, 0, 4, 1e6, 1e6, 1e6, -1, 1, 22, 0, 1e6, *([0] * 7), 2)
            + pack('<4f32x4f32x', 0, 0, 0, 1, 1, 0, 24, 1))


def car(handle, y, speed, bias, player):
    return (pack('<ii6fi5f', handle, 445, -1, -2, -1, 1, 2, 1, 0, 0, 3, .55, 0, -1.5)
            + pack('<19f', 0, y, 1, 0, *AXES, 0, speed, 0, 0, 0, 0)
            + pack('<4f??i', 0, 0, 0, 0, player, False, 0)
            + pack('<?10f3i', True, 2.2, .00152, 10, 40, -10, .00364, bias, .8, .75, .45, ord('F'), 5, 3)
            + pack('<18f', -10, -.5, -10, 12, 8, -.5, 22, 16, 6, 30, 24, 13, 36, 32, 22, 40, 40, 30)
            + pack('<iff?', 2, .25, .7, player))


def wall(measured):
    heights = (.5, .25) if measured else (-1, -1)
    return (pack('<i24x13fi???I', 10044, 5, 6, 7, 0, *AXES, 1, True, False, True, 2)
            + pack('<9f', 0, 0, 1, 2, .1, 1, 0, *heights) + pack('<9f', 3, 0, 1, 2, .1, 1, 0, -1, -1))


def segment(start, stop, speed, *, takeover=None, scenery=False):
    # Each 200 ms snapshot includes the control ticks since the last snapshot.
    data = bytearray()
    ticks = bytearray()
    for ms in range(start, stop, 100):
        manual = takeover is not None and ms >= takeover
        ticks.extend(pack('<If26x7fB4f??', ms, speed, 10, 15, 18, 15, 10, 6.5, 6.5,
                          4 if manual else 0, 0, .25 if manual else 0, 0, 1, False, not manual))
        if ms % 200:
            continue
        frame = (pack('<I', len(ticks)) + ticks + bytes(17) + car(1, 0, speed, .6, False)
                 + pack('<I', 1) + car(22, 25, 0, .5, True) + pack('<II', 0, int(scenery))
                 + (wall(ms >= 32500) if scenery else b'') + ROAD + SETTINGS + PREDICTION + FALLBACK)
        data.extend(pack('<II', len(frame), ms) + frame)
        ticks.clear()
    return data + pack('<II', 0, len(ticks)) + ticks


def samples(root):
    for name, start, payload in (
        ('full', 1000, segment(1000, 10200, 12)),
        ('paused', 14000, segment(14000, 16000, 0) + segment(20000, 21000, 8)),
        ('manual', 30000, segment(30000, 31000, 7, takeover=30400)),
        ('wall', 32000, segment(32000, 33000, 6, scenery=True)),
    ):
        path = root / f'legacy-{name}.ride'
        path.write_bytes(pack('<8sII', b'RIDELOGC', start, 4) + payload)
        yield path
