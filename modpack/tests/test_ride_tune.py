import math
import struct
import unittest

from tools.gameplay_tests import ride_tune
from tools.gameplay_tests.ride_tune import Window

DT = .04
MPS = 20
ROAD = ((0., 0.), (0., 600.))


def drive(offset, seconds=15):
    """Northbound poses: (time, x, y, heading), with x given by offset(time)."""
    rows = []
    for i in range(round(seconds / DT) + 1):
        t = i * DT
        slope = (offset(t + .01) - offset(t - .01)) / .02
        rows.append((t, offset(t), 5 + MPS * t, math.atan2(-slope, MPS)))
    return rows


def ease(t, start, length):
    """0 to 1 between start and start + length."""
    u = min(1., max(0., (t - start) / length))
    return u * u * (3 - 2 * u)


def straight(t):
    return 0.


def overtake(t):
    return -4 * (ease(t, 3, 2) - ease(t, 8, 2))


def zigzag(t):
    return 4 * math.sin(2 * math.pi * t / 4)


def plan(offset, t0, mps=MPS):
    """Planned (x, y, heading) samples every 0.1 s from t0."""
    return [(offset(t0 + k * .1 * mps / MPS), 5 + MPS * t0 + mps * k * .1, 0.) for k in range(19)]


def measure(rows, lane=lambda x: x, plans=None, route=ROAD):
    """Run the real reader over a simulator reply built from poses."""
    raw = struct.pack("<IB3f", len(rows), 0, -1, 600, 300)
    for i, (t, x, y, heading) in enumerate(rows):
        points = plans(i, t) if plans and i % 2 == 0 else ()
        raw += ride_tune.STEP.pack(t, x, y, 0, heading, MPS, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 9, 9,
                                   100 if points else 0, 1, len(points))
        raw += b"".join(struct.pack("<3f", *p) for p in points)
    raw += struct.pack("<I", 0)
    for _, x, _, _ in rows:
        raw += ride_tune.TAIL.pack(0, 0, lane(x), 0, True) + struct.pack("<II", 0, 0)
    window = Window("run", 0, rows[-1][0], True, 75, 18, (), b"", route, route[-1], 300, {"ego": (0, 0, 1, 2)}, "w")
    return ride_tune.measure(window, raw)


class WeavingTests(unittest.TestCase):
    def swings(self, route, track, lanes=None):
        return ride_tune.swings(ride_tune.sideways(route, track, lanes))

    def test_only_a_zigzag_scores_high(self):
        # The lane offset wraps when a car crosses into the next 4 m lane.
        wrapped = lambda x: (x + 2) % 4 - 2 + .001
        results = {f.__name__: measure(drive(f), wrapped, lambda i, t, f=f: plan(f, t))
                   for f in (straight, overtake, zigzag)}
        self.assertEqual(results["straight"]["swings"], [])
        out, back = results["overtake"]["swings"]
        self.assertAlmostEqual(out["m"], -4, delta=.3)
        self.assertAlmostEqual(back["m"], 4, delta=.3)
        # The time spent alongside belongs to neither swing.
        self.assertTrue(3 <= out["t"] < out["end"] <= 5 and 8 <= back["t"] < back["end"] <= 10)
        self.assertGreaterEqual(len(results["zigzag"]["swings"]), 7)
        rate = {name: ride_tune.summary([r])["swings"] for name, r in results.items()}
        self.assertEqual(rate["straight"], 0)
        self.assertGreater(rate["zigzag"], 3 * rate["overtake"])
        # Following one steady plan is not indecision, whatever its shape.
        self.assertEqual({r["jumps"] for r in results.values()}, {0})

    def test_small_or_slow_movement_is_not_a_swing(self):
        self.assertEqual(self.swings(ROAD, drive(lambda t: .8 * math.sin(2 * t))), [])
        self.assertEqual(self.swings(ROAD, drive(lambda t: .4 * t)), [])

    def test_lane_geometry_is_not_a_swing(self):
        def shift(t):
            return 4 * ease(t, 5, 2)
        followed = drive(shift)
        # The car follows its lane sideways, then a lane moves away from a car driving straight.
        self.assertEqual(self.swings(ROAD, followed, [.1] * len(followed)), [])
        still = drive(straight)
        self.assertEqual(self.swings(ROAD, still, [.1 - shift(row[0]) for row in still]), [])
        # Unknown lanes fall back to the movement across the road.
        self.assertEqual(len(self.swings(ROAD, followed, [None] * len(followed))), 1)

    def test_bends_and_turning_round_are_not_swings(self):
        # A right turn cutting well inside the corner.
        route = ((0., 0.), (0., 150.), (150., 150.))
        track, r = [], 12
        for i in range(400):
            s = i * .8
            arc = min(max(s - (150 - r), 0), r * math.pi / 2) / r
            before, after = min(s, 150 - r), max(s - (150 - r) - r * math.pi / 2, 0)
            track.append((i * DT, r * (1 - math.cos(arc)) + after, before + r * math.sin(arc), -arc))
        self.assertEqual(self.swings(route, [row for row in track if row[1] < 140]), [])
        # A U-turn, 8 m across the road.
        turn = [(i * DT, 4 * math.cos(a), 100 - 4 * math.sin(a), math.pi - a)
                for i in range(76) for a in [math.pi * i / 75]]
        self.assertEqual(self.swings(ROAD, turn), [])

    def test_plan_jumps_ignore_speed_and_bends(self):
        def flipping(i, t):
            side = 3 if i // 2 % 2 else -3
            return plan(lambda at: side * ease(at, t, 1.5), t)
        self.assertGreater(ride_tune.summary([measure(drive(straight), plans=flipping)])["jumps"], 10)
        speeds = lambda i, t: plan(straight, t, 8 if i // 2 % 2 else 30)
        self.assertEqual(measure(drive(straight), plans=speeds)["jumps"], 0)
        # The same flips do not count around a bend.
        bend = ((0., 0.), (0., 20.), (300., 20.))
        self.assertEqual(measure(drive(straight, 1.5), plans=flipping, route=bend)["jumps"], 0)
        self.assertGreater(measure(drive(straight, 1.5), plans=flipping)["jumps"], 10)


if __name__ == "__main__":
    unittest.main()
