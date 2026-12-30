from argparse import Namespace
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock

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
        self.assertEqual(drives[1]["args"], "507 -2262.27 698.58 49 168.2 -2594.96 -196.6")
        self.assertEqual(self.load([drives[1]["route"]])[0]["args"], drives[1]["args"])  # its rerun file

    def test_bad_routes_are_refused_before_a_game_starts(self):
        for bad in ([], {}, [dict(ROUTE, name="../x")], [ROUTE, ROUTE], [dict(ROUTE, cars=[])],
                    [dict(ROUTE, cars=[7])], [dict(ROUTE, pin=[1])], [dict(ROUTE, start=[1, 2, "3"])],
                    [dict(ROUTE, heading=float("nan"))], [dict(ROUTE, extra=1)]):
            with self.subTest(bad), self.assertRaises(ValueError):
                self.load(bad)

    def test_committed_routes_load(self):
        for path in Path(batch.__file__).with_name("routes").glob("*.json"):
            self.assertTrue(batch.load(path))

    def run_batch(self, reports, repeat=1):
        drives = self.load([ROUTE], repeat)
        args = Namespace(routes=self.file, fresh=False, warm=True, repeat=repeat)
        seen = []

        def run_case(args, suite, build, index):
            seen.append(args.case_args)
            return dict(run_id=f"run{index}", total_s=1, build={"ok": 1}, step="route", **reports[index])

        with mock.patch.object(warm, "ROOT", self.root), mock.patch.object(warm, "close") as close, \
                mock.patch("builtins.print"):
            result = batch.run(args, None, drives, run_case)
        report = json.loads(next(self.root.glob("build/test-runs/*/batch.json")).read_text())
        return result, report, seen, close.call_count

    def test_stuck_keeps_the_game_and_a_crash_replaces_it(self):
        def end(outcome, pid):
            return dict(verdict="PASS" if outcome == "arrived" else "FAIL", clean=True, outcome=outcome, game_pid=pid,
                        travel_ms=50000, damage_events=1, health=900, remaining_m=5)

        crash = dict(verdict="CRASH", actual="game exited before result", game_pid=1)
        (status, clean), report, seen, closed = self.run_batch(
            [end("stuck", 1), crash, end("arrived", 2), end("arrived", 2)], 2)
        self.assertEqual((status, clean, closed), (1, True, 1))
        self.assertEqual(len(set(seen)), 2)  # each request names its own car
        self.assertEqual(seen, [d["args"] for d in self.load([ROUTE], 2)])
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
            rows = [dict(common, step="route", event=e) for e in ("enter", "all conditions satisfied")]
            rows.append(dict(common, step="reset", event="removed"))
            (self.root / "timeline.jsonl").write_text("\n".join(json.dumps(dict(r, elapsed_ms=1)) for r in rows))
            (self.root / "result.json").write_text(json.dumps(dict(
                common, verdict="PASS", step="route", elapsed_ms=3, scenario_ms=1, reset_ms=1)))
            result = registry.check(self.root, "r", batch.CASE)
            self.assertEqual((result["verdict"], result["clean"], result["outcome"]), (verdict, True, outcome))


if __name__ == "__main__":
    unittest.main()
