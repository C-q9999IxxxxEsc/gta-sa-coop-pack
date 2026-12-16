import json
from pathlib import Path
import struct
import tempfile
import unittest

from tools.gameplay_tests.capture import checksum
from tools.gameplay_tests.registry import check, discover


class GameplayEvidenceTests(unittest.TestCase):
    """The runner must reject a false positive even if the probe wrote PASS."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name)
        self.scenario = "fair-police/bike-response"
        self.run_id = "1" * 32
        self.result = dict(run_id=self.run_id, scenario=self.scenario, world=3, verdict="PASS", step="patrol",
                           assignments=1, elapsed_ms=5000, scenario_ms=3000, reset_ms=20)
        self.rows = [
            dict(event="seeded", seat=-1, patrol_seat=1),
            dict(event="synthetic damage", officer={"handle": 3}, suspect={"handle": 2}, victim={"handle": 1},
                 vehicle_model=523, seat=-1, patrol_seat=1),
            dict(event="assign", selected=3, assigned_target=2, token=5),
            dict(event="transition", slots=[-1, -1, -1, 1000, 709], child=704, target=2),
            dict(event="transition", slots=[-1, -1, -1, 1000, 912], foot=1, seat=-2, target=2, child=1001),
            dict(event="retire", retire_mode=2),
            dict(event="enter", step="patrol"),
            dict(event="walk start", step="patrol", slots=[-1, -1, -1, -1, 912], walk_m=0, game_ms=1000,
                 move=4, eligible=1, busy=0, foot=1, status=7),
            dict(event="all conditions satisfied", step="patrol", slots=[-1, -1, -1, -1, 912], walk_m=1.6,
                 game_ms=2000, move=4, eligible=1, busy=0, foot=1, status=7),
            dict(event="removed", step="reset"),
        ]
        self.prefix = "seq=10 victim=0:0000/1 suspect=0:0000/2 cop=0:0000/"
        self.log = [self.prefix + f"3 branch=short status=1 {event}" for event in ("issued", "confirmed", "finished")]
        self.write_capture()

    def write_capture(self, model=523, officer=3):
        data = struct.pack("<8s32s4i2I", b"FPFLT001", self.run_id.encode(), model, 1, 2, officer, 0, 10)
        data += bytes(152 * 10)
        (self.path / "dispatch.fpf").write_bytes(data + struct.pack("<I", checksum(data)))

    def verify(self):
        (self.path / "result.json").write_text(json.dumps(self.result))
        (self.path / "timeline.jsonl").write_text("\n".join(
            json.dumps(dict(run_id=self.run_id, scenario=self.scenario, world=3, step="dismount", slots=[-1] * 5) | r)
            for r in self.rows))
        if self.log:
            (self.path / "FairPolice.log").write_text("\n".join(self.log))
        return check(self.path, self.run_id, self.scenario)

    def test_capture_must_match_trigger(self):
        self.write_capture(officer=4)
        with self.assertRaisesRegex(ValueError, "unrelated dispatch"):
            self.verify()

    def test_car_requires_a_real_car_driver(self):
        self.scenario = self.result["scenario"] = "fair-police/car-response"
        with self.assertRaisesRegex(ValueError, "vehicle"):
            self.verify()
        self.rows[1]["vehicle_model"] = 596
        self.write_capture(model=596)
        self.assertEqual(self.verify()["verdict"], "PASS")
        self.rows[1]["seat"] = 0
        with self.assertRaisesRegex(ValueError, "driver"):
            self.verify()

    def test_wrong_scenario_even_with_matching_run_id(self):
        for item in (self.result, self.rows[2]):
            item["scenario"] = "fair-police/car-response"
            with self.assertRaisesRegex(ValueError, "unrelated"):
                self.verify()
            item["scenario"] = self.scenario

    def test_discover_new_case_without_editing_runner(self):
        suite = self.path / "traffic"
        suite.mkdir()
        (suite / "stop.cpp").touch()
        (self.path / "Fixtures.cpp").touch()
        cases = discover(self.path)
        self.assertEqual(list(cases), ["traffic/stop"])
        self.assertIsNone(cases["traffic/stop"].plugin)

    def test_core_case_requires_completion_and_same_world_cleanup_without_mod_log(self):
        self.scenario = self.result["scenario"] = "ambient/civilian-snapshot"
        self.log = []
        self.result["step"] = "snapshot"
        self.rows = [dict(step="snapshot", event="enter"), dict(step="snapshot", event="all conditions satisfied"),
                     dict(step="reset", event="removed")]
        self.assertEqual(self.verify()["verdict"], "PASS")
        self.rows[-1]["world"] = 4
        with self.assertRaisesRegex(ValueError, "world changed"):
            self.verify()
        self.rows.pop()
        with self.assertRaisesRegex(ValueError, "reset missing"):
            self.verify()

    def test_complete_run_and_old_selection_failure(self):
        self.assertEqual(self.verify()["verdict"], "PASS")
        self.result.update(step="selection", verdict="FAIL", assignments=0)
        self.rows = self.rows[:2] + self.rows[-1:]
        self.log = [self.prefix + "-1 branch=short status=-1 no officer"]
        self.assertEqual(self.verify()["actual"], "no officer")

    def test_stale_result_or_mixed_runs(self):
        for item in (self.result, self.rows[3]):
            item["run_id"] = "previous"
            with self.assertRaisesRegex(ValueError, "stale"):
                self.verify()
            item["run_id"] = self.run_id

    def test_dispatch_log_cannot_substitute_for_exit_and_movement(self):
        for index, change in [(2, {"assigned_target": 4}), (3, {"child": -1}), (4, {"seat": -1}),
                              (-3, {"slots": [-1, 508, -1, -1, 912]}), (-2, {"walk_m": 0}),
                              (-2, {"game_ms": 1500}), (-1, {"event": "failed"})]:
            with self.subTest(change=change):
                original = self.rows[index]
                self.rows[index] = original | change
                with self.assertRaises(ValueError):
                    self.verify()
                self.rows[index] = original

    def test_interruption_requires_new_walk_start(self):
        self.rows.insert(-2, self.rows[-3] | dict(event="transition", slots=[-1, -1, 911, -1, 912]))
        with self.assertRaisesRegex(ValueError, "interrupted"):
            self.verify()
        self.rows.insert(-2, self.rows[-4] | dict(game_ms=1100))
        self.assertEqual(self.verify()["verdict"], "PASS")

    def test_duplicate_assignment(self):
        self.rows.insert(3, self.rows[2])
        with self.assertRaisesRegex(ValueError, "duplicate"):
            self.verify()

    def test_empty_script_slot_above_stuck_foot_patrol_is_not_recovery(self):
        self.rows[-2].update(slots=[-1, -1, -1, -1, 203], move=1, walk_m=0)
        with self.assertRaisesRegex(ValueError, "patrol"):
            self.verify()
