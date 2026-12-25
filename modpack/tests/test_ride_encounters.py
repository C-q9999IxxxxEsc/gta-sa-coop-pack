"""Incidents from recorded rides that the driver must handle. Known failures are marked as expected failures.

Clips live in modpack/tests/ride_clips. RIDE_CLIPS can name a folder with more, such as a new clip that is not
committed yet. Without its clip a test is skipped. An unexpected success means every start passes now: remove the entry from BROKEN.
"""
import math
import os
from pathlib import Path
import tempfile
from types import SimpleNamespace as Obj
import unittest

from tools.gameplay_tests import native, ride_checks, ride_clip

COMMITTED = Path(__file__).parent / "ride_clips"
BEFORE = 5, 4.5, 4, 3.5, 3, 2.5, 2

# Clip: time of the incident, and how long before it each simulated drive starts. One start is not
# enough: small differences decide whether these cars meet.
CRASHES = {
    "parked-hill": (16.45, BEFORE),          # car behind a crest
    "crest-new": (3.31, (3, 2.5, 2)),        # oncoming car behind a crest
    "old-hill-r5": (44.8, BEFORE),           # oncoming car downhill
    "pullout-507": (24.64, BEFORE),          # pulls out into a car alongside
    "crossing-user": (55.45, BEFORE),        # car crossing a junction
    "stopped-ahead-560": (28.23, BEFORE),    # car ahead stops
    "turning-r5": (48.13, BEFORE),           # car ahead turns
    "turning-ahead-507": (42.96, (4, 3.5, 3, 2.5)),
    "light-r2": (84.80, (4, 3.5, 3, 2)),
}
LANES = {
    "lane-u17": (17.4, BEFORE),
    "lane-u20": (20.4, BEFORE),
    "lane-u74": (73.9, BEFORE),
    "lane-u82": (82.0, BEFORE),
}
STUCK = {"stuck-wall": (51, (0, -.5, -1, -1.5, -2))}
UTURNS = {name: (0, (0, -.5, -1)) for name in ("uturn-a", "uturn-b", "old-uturn-r2")}
WRONG_WAY = {"wrong": (0, (0, -.5, -1))}
# The simulator does not repeat these reliably. Clip: time of the incident and the car we hit.
DECISIONS = {
    "stopped-ahead-507": (28.25, 3590),
    "sideswipe-r4": (26.13, 6402),
    "turning-r4": (35.49, 8706),
    "pullout-560": (25.23, 8193),
    "old-rear-r4": (83.3, 15623),
    "old-clip-r1": (30.7, 6920),
}
FALSE_WALL = "downhill-r4", "stopped-r5"

BROKEN = {*CRASHES, *LANES, *STUCK, *UTURNS, *WRONG_WAY, *DECISIONS} - {
    "crest-new", "light-r2", "parked-hill", "stuck-wall", "uturn-a", "uturn-b", "wrong"}


class EncounterTests(unittest.TestCase):
    def setUp(self):
        """Replay here and only judge in the test: an expected failure would also hide a broken clip or tool."""
        name = self._testMethodName.removeprefix("test_").replace("_", "-")
        if not native.build.CXX.exists():
            self.skipTest("requires repository llvm-mingw")
        folders = [COMMITTED] + [Path(p) for p in [os.environ.get("RIDE_CLIPS")] if p]
        clip = next((f / f"{name}.zip" for f in folders if (f / f"{name}.zip").exists()), None)
        if not clip:
            self.skipTest(f"no local clip {name}.zip; set RIDE_CLIPS to the folder that has it")
        with tempfile.TemporaryDirectory() as temp:
            recording = ride_clip.load(clip, Path(temp) / name)
            if name in DECISIONS:
                event, handle = DECISIONS[name]
                self.result = ride_checks.decisions(recording, handle, event - 2, event - .9)
            elif name in FALSE_WALL:
                self.result = ride_checks.lost_options(recording)
            else:
                event, before = (CRASHES | LANES | STUCK | UTURNS | WRONG_WAY)[name]
                self.result = ride_checks.drive(recording, [event - b for b in before])
        self.assertTrue(self.result)

    def check_drives(self, judge):
        problems = {start: judge(drive) for start, drive in self.result.items()}
        failed = [f"from {start:.2f} s: {problem}" for start, problem in problems.items() if problem]
        self.assertFalse(failed, f"{len(failed)} of {len(problems)} starts failed\n" + "\n".join(failed))

    def check_crash(self):
        self.check_drives(lambda d: (hit := d.contact()) and f"hit {hit}")

    def check_lane(self):
        def judge(drive):
            seconds, since = drive.over_centre()
            if seconds > .5:
                return f"{seconds:.2f} s over the centre line from {since:.1f} s"
            ours, recorded = drive.progress()
            return ours < recorded / 2 and f"only {ours:.0f} m, the recorded drive made {recorded:.0f} m"
        self.check_drives(judge)

    def check_stuck(self):
        def judge(drive):
            if hit := drive.contact(8):
                return f"hit {hit}"
            return (far := drive.reach(8)) < 8 and f"only {far:.1f} m away after 8 s"
        self.check_drives(judge)

    def check_uturn(self):
        def judge(drive):
            if hit := drive.contact(6):
                return f"hit {hit}"
            closest = min((angle for t, angle, _ in drive.off_route() if t <= 6), default=180)
            return closest >= 45 and f"still {closest:.0f} degrees off the route after 6 s"
        self.check_drives(judge)

    def check_wrong_way(self):
        def judge(drive):
            fastest = max((speed for _, angle, speed in drive.off_route() if angle > 110), default=0)
            return fastest >= 10 and f"{fastest:.0f} m/s while facing away from the route"
        self.check_drives(judge)

    def check_decision(self):
        # Later replans may have no way out left; that is the fault of the earlier ones.
        bad = [d for d in self.result if d.hit is not None and d.clear]
        self.assertFalse(bad, f"{len(bad)} of {len(self.result)} plans run into the car although others stay clear\n" +
                         "\n".join(f"{d.t:.2f} s: hits after {d.hit:.2f} s, {d.clear} of {d.candidates} clear" for d in bad))

    def check_false_wall(self):
        bad = [row for row in self.result if row[1] < row[2] / 2]
        self.assertFalse(bad, f"a wall under the road removes most options in {len(bad)} of {len(self.result)} replans\n" +
                         "\n".join(f"{t:.2f} s: {n} left of {m}" for t, n, m in bad))


class CheckTests(unittest.TestCase):
    """The measurements themselves, without a clip or the simulator."""

    def drive(self, headings, car=None):
        """10 m/s from the origin beside a northbound route, one second per step. car: (y, speed)."""
        x = y = 0
        steps = []
        for t, h in enumerate(headings):
            cars = [(1, 7, 0, car[0] + car[1]*t, 0, 0, 0, car[1])] if car else []
            steps.append(Obj(t_sec=t, x=x, y=y, z=0, heading_rad=h, speed_mps=10, collision_flags=0,
                             min_static_gap_m=9, vehicles=cars, pedestrians=[]))
            x, y = x - 10*math.sin(h), y + 10*math.cos(h)
        snapshot = Obj(elapsed_ms=0, ego=Obj(profile=Obj(model_id=1)),
                       road=Obj(waypoints=[Obj(position=(0, y, 0)) for y in range(-100, 101, 50)]))
        return ride_checks.Drive(None, [snapshot], steps, {1: (0, 0, 1, 2)})

    def test_angle_to_the_route(self):
        angles = [angle for _, angle, _ in self.drive([math.pi, math.pi/2, 0]).off_route()]
        for angle, expected in zip(angles, (180, 90, 0)):
            self.assertAlmostEqual(angle, expected, places=4)

    def test_only_contacts_we_cause_count(self):
        ahead = self.drive([0]*5, car=(30, 0)).contact()
        self.assertEqual((ahead.what, ahead.t), ("car #7", 3))
        self.assertIsNone(self.drive([0]*5, car=(30, 0)).contact(2))
        self.assertIsNone(self.drive([0]*5, car=(60, 0)).contact())
        self.assertIsNone(self.drive([0]*5, car=(-13, 15)).contact(2))   # runs into our rear
        self.assertIsNone(self.drive([0]*2, car=(3, 0)).contact(0))      # touching at the start


for names, check in ((CRASHES, EncounterTests.check_crash), (LANES, EncounterTests.check_lane),
                     (STUCK, EncounterTests.check_stuck), (UTURNS, EncounterTests.check_uturn),
                     (WRONG_WAY, EncounterTests.check_wrong_way), (DECISIONS, EncounterTests.check_decision),
                     (FALSE_WALL, EncounterTests.check_false_wall)):
    for name in names:
        def test(self, check=check):
            check(self)
        setattr(EncounterTests, "test_" + name.replace("-", "_"),
                unittest.expectedFailure(test) if name in BROKEN else test)


if __name__ == "__main__":
    unittest.main()
