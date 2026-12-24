from argparse import Namespace
import json
import os
from pathlib import Path
import tempfile
import time
import unittest
from unittest import mock

from tools import test as test_runner
from tools import modpack  # noqa: F401  Set up the tools import path used by the command-line runner.
from tools.gameplay_tests import registry, route_batch as batch, warm

ROUTE = dict(name="coast", cars=[560, 507], start=[-2262.27, 698.58, 49], heading=168.2, pin=[-2594.96, -196.6])


class RouteBatchTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.file = self.root / "routes.json"

    def load(self, routes, repeat=1):
        self.file.write_text(json.dumps(routes))
        return batch.load(self.file, repeat)

    def test_routes_expand_to_interleaved_cars_and_repeats(self):
        drives = self.load([ROUTE], 2)
        self.assertEqual([d["name"] for d in drives], ["coast-560-1", "coast-507-1", "coast-560-2", "coast-507-2"])
        self.assertEqual(drives[1]["args"], "507 -2262.27 698.58 49 168.2 -2594.96 -196.6 0 0 119.6")
        self.assertEqual(self.load([drives[1]["route"]])[0]["args"], drives[1]["args"])  # its rerun file

    def test_bad_routes_are_refused_before_a_game_starts(self):
        for bad in ([], {}, [dict(ROUTE, name="../x")], [ROUTE, ROUTE], [dict(ROUTE, cars=[])],
                    [dict(ROUTE, cars=[7])], [dict(ROUTE, pin=[1])], [dict(ROUTE, start=[1, 2, "3"])],
                    [dict(ROUTE, heading=float("nan"))], [dict(ROUTE, extra=1)], [dict(ROUTE, speed=-1)],
                    [dict(ROUTE, drive_m="9")]):
            with self.subTest(bad), self.assertRaises(ValueError):
                self.load(bad)

    def test_the_time_limit_follows_the_length_of_the_drive(self):
        short = self.load([dict(ROUTE, cars=[560], speed=12.5, drive_m=240)])[0]
        self.assertEqual((short["limit_s"], short["args"].split()[-3:]), (60, ["12.5", "240", "60.0"]))
        self.assertEqual(self.load([short["route"]])[0]["args"], short["args"])

    def test_a_batch_over_the_budget_is_refused_before_anything_starts(self):
        drives = self.load([ROUTE], 2)
        self.assertIsNone(batch.over_budget(drives[:2], 5, False))
        self.assertIn("over the budget of 5", batch.over_budget(drives, 5, False))
        self.assertIsNone(batch.over_budget(drives, 10, False))
        self.assertGreater(batch.longest(drives, True), batch.longest(drives))
        command = ["test.py", batch.CASE, "--game", "--routes", str(self.file)]
        self.file.write_text(json.dumps([ROUTE]))
        for extra, started in (["--repeat", "2"], False), (["--repeat", "2", "--minutes", "10"], True):
            with self.subTest(extra), mock.patch("sys.argv", command + extra), \
                    mock.patch.object(batch, "run", return_value=(0, True)) as run, \
                    mock.patch.object(warm, "exclusive"), mock.patch.object(warm, "close"), \
                    mock.patch("sys.stderr"):
                if started:
                    self.assertEqual(test_runner.main(), 0)
                else:
                    self.assertRaises(SystemExit, test_runner.main)
                self.assertEqual(run.called, started)

    def test_a_short_start_takes_position_speed_and_pin_from_a_recording(self):
        def world(second):  # north at 10 m/s
            return dict(elapsed_ms=second * 1000, ego=dict(model=560, pos=(5, 10 * second, 3), heading_rad=0,
                                                           forward=(0, 1, 0), vel_mps=(0, 10, 0)))

        ride = self.root / "a_ride.ride"
        ride.touch()
        recording = (None, None, [world(s) for s in range(41)], [dict(target=[5, 900])] * 41, None)
        with mock.patch.object(batch.Reader, "read", return_value=recording):
            route = batch.short_start(ride, 30, [560, 507])
            self.assertEqual(route, dict(name="a-ride-30s", cars=[560, 507], start=[5, 200, 3], heading=0, pin=[5, 900],
                                         speed=10, drive_m=100 + batch.PAST_M))
            self.assertLess(batch.longest(batch.expand([route])), 5 * 60)
            self.assertEqual(batch.short_start(ride, 4)["start"], [5, 0, 3])  # less than 10 s into the recording
            self.assertRaises(ValueError, batch.short_start, ride, 41)

    def test_committed_routes_load(self):
        for path in Path(batch.__file__).with_name("routes").glob("*.json"):
            self.assertTrue(batch.load(path))

    def test_only_this_drives_recordings_are_moved(self):
        source, artifacts = self.root / "SelfDriving", self.root / "run"
        source.mkdir()
        artifacts.mkdir()
        for name, size in (("1-77.ride", 1), ("2-77.ride", 5), ("3-78.ride", 9), ("4-177.ride", 9), ("0-77.ride", 9)):
            (source / name).write_bytes(b"x" * size)
        now = time.time()
        os.utime(source / "0-77.ride", (now - 999, now - 999))  # an older game that had the same PID
        moved = batch.keep_rides(artifacts, "coast", 77, now, source)
        self.assertEqual([Path(m).name for m in moved], ["coast.ride", "coast-part2.ride"])
        self.assertEqual((artifacts / "coast.ride").stat().st_size, 5)
        self.assertEqual(sorted(f.name for f in source.iterdir()), ["0-77.ride", "3-78.ride", "4-177.ride"])
        self.assertEqual(batch.keep_rides(artifacts, "coast", None, now, source), [])

    def run_batch(self, reports, repeat=1, keep_going=False, deadline=None):
        drives = self.load([ROUTE], repeat)
        args = Namespace(routes=self.file, fresh=False, warm=True, repeat=repeat, record_ride=False,
                         keep_going=keep_going, minutes=None, timeout=None, deadline=None)
        seen = []

        def run_case(args, suite, build, index):
            seen.append(args.case_args)
            args.deadline = deadline
            return dict(run_id=f"run{index}", total_s=1, build={"ok": 1}, step="flush", **reports[index])

        with mock.patch.object(warm, "ROOT", self.root), mock.patch.object(warm, "close") as close, \
                mock.patch.object(batch, "keep_rides", return_value=[]), mock.patch("builtins.print"):
            result = batch.run(args, None, drives, run_case)
        report = json.loads(next(self.root.glob("build/test-runs/*/batch.json")).read_text())
        return result, report, seen, close.call_count

    @staticmethod
    def end(outcome, pid=1, health=900):
        return dict(verdict="PASS" if outcome == "arrived" else "FAIL", clean=True, outcome=outcome, game_pid=pid,
                    travel_ms=50000, damage_events=1, health=health, remaining_m=5)

    def test_the_first_bad_drive_ends_the_batch(self):
        for bad in (self.end("stuck"), self.end("wrecked"), self.end("time limit"), self.end("arrived", health=600)):
            with self.subTest(bad):
                (status, clean), report, seen, _ = self.run_batch([self.end("arrived"), bad], 2)
                self.assertEqual((status, clean, len(seen)), (1, True, 2))
                self.assertEqual((report["measured"], report["complete"]), (2, False))
                self.assertIn("coast-507-1", report["stopped"])

    def test_used_up_time_ends_the_batch_and_keeps_its_results(self):
        (status, clean), report, seen, _ = self.run_batch([self.end("arrived")], 2, deadline=time.monotonic() + 60)
        self.assertEqual((status, clean, len(seen)), (1, True, 1))
        self.assertEqual((report["measured"], report["stopped"]), (1, "5 minutes are used up"))
        self.assertEqual(report["runs"][0]["outcome"], "arrived")

    def test_stuck_keeps_the_game_and_a_crash_replaces_it(self):
        end = self.end
        crash = dict(verdict="CRASH", actual="game exited before result", game_pid=1)
        (status, clean), report, seen, closed = self.run_batch(
            [end("stuck", 1), crash, end("arrived", 2), end("arrived", 2)], 2, keep_going=True)
        self.assertEqual((status, clean, closed), (1, True, 1))
        self.assertEqual(len(set(seen)), 2)  # each request names its own car
        self.assertTrue(all(s.endswith(" 0") for s in seen))  # recordings fill the disk: only on request
        self.assertEqual((report["measured"], report["games"], report["complete"]), (3, 2, True))
        self.assertEqual(report["summary"]["coast-560"]["outcomes"], {"arrived": 1, "stuck": 1})
        self.assertEqual(report["summary"]["coast-507"]["outcomes"], {"arrived": 1, "no result": 1})
        self.assertEqual(report["runs"][1]["error"], "game exited before result")

    def test_broken_setup_stops_the_batch(self):
        (status, clean), report, seen, _ = self.run_batch([dict(verdict="SETUP_ERROR", actual="no")] * 4, 2)
        self.assertEqual((status, clean, len(seen), report["complete"]), (1, False, batch.MAX_LOST, False))

    def test_a_stuck_drive_is_a_clean_failure(self):
        for outcome, verdict in (("arrived", "PASS"), ("stuck", "FAIL")):
            common = dict(run_id="r", scenario=batch.CASE, world=1, outcome=outcome)
            rows = [dict(common, step="flush", event=e) for e in ("enter", "all conditions satisfied")]
            rows.append(dict(common, step="reset", event="removed"))
            (self.root / "timeline.jsonl").write_text("\n".join(json.dumps(dict(r, elapsed_ms=1)) for r in rows))
            (self.root / "result.json").write_text(json.dumps(dict(
                common, verdict="PASS", step="flush", elapsed_ms=3, scenario_ms=1, reset_ms=1)))
            result = registry.check(self.root, "r", batch.CASE)
            self.assertEqual((result["verdict"], result["clean"], result["outcome"]), (verdict, True, outcome))


if __name__ == "__main__":
    unittest.main()
