import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

from tools.gameplay_tests.capture import checksum
from tools.gameplay_tests.diagnostics import traffic_stop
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
                 move=4, eligible=1, busy=0, foot=1, status=7, officer={"handle": 3, "pos": [0.0, 0.0, 13.5]}),
            dict(event="all conditions satisfied", step="patrol", slots=[-1, -1, -1, -1, 912], walk_m=1.6,
                 game_ms=2000, move=4, eligible=1, busy=0, foot=1, status=7,
                 officer={"handle": 3, "pos": [1.6, 0.0, 13.5]}),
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
        # Timeline-only tests exercise the oracle independently of binary replay
        # decoding, which is tested with real captures in test_replay.
        meta = dict(role="solo", world=self.result["world"], local=0, ticks=10, truncated=False)
        with patch("tools.gameplay_tests.fair_police.flight.validate", return_value=meta):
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

    def test_downtown_requires_timed_arrival_in_actual_cross_traffic(self):
        self.scenario = self.result["scenario"] = "ask-for-ride/downtown-traffic"
        self.result["step"] = "downtown"
        final = dict(step="downtown", event="all conditions satisfied", elapsed_ms=110000, travel_ms=106000,
                      phase=5, remaining_m=29, health=900, moving_cars=25, crossing_cars=2)
        self.rows = [dict(step="downtown", event="enter"),
                     dict(event="GPS driving", hurry=1, remaining_m=1180),
                     dict(event="progress", moving_cars=15, crossing_cars=1),
                     final | dict(event="arrived downtown"), final, dict(step="reset", event="removed")]
        self.assertEqual(self.verify()["verdict"], "PASS")
        for change in (dict(travel_ms=120001), dict(remaining_m=80), dict(health=500)):
            self.rows[-2] = final | change
            self.assertEqual(self.verify()["verdict"], "FAIL")
        self.rows[-2] = final
        for row in self.rows[2:-1]:
            row["crossing_cars"] = 0
        self.assertEqual(self.verify()["verdict"], "FAIL")

    def test_junction_requires_both_turns_before_arrival(self):
        self.scenario = self.result["scenario"] = "ask-for-ride/downtown-junction"
        self.result["step"] = "downtown"
        final = dict(step="downtown", event="all conditions satisfied", elapsed_ms=33000, travel_ms=29000,
                      phase=5, remaining_m=27, health=975, moving_cars=7, crossing_cars=1)
        self.rows = [dict(step="downtown", event="enter"), dict(event="GPS driving", hurry=1, remaining_m=254),
                     dict(event="junction entry", x=1770, y=-1468, z=13),
                     dict(event="junction exit", x=1750, y=-1441, z=13),
                     final | dict(event="arrived downtown"), final, dict(step="reset", event="removed")]
        self.assertEqual(self.verify()["verdict"], "PASS")
        for index, change in [(2, dict(z=3)), (3, dict(y=-1500))]:
            saved = self.rows[index]
            self.rows[index] = saved | change
            with self.assertRaisesRegex(ValueError, "missing or out-of-order"):
                self.verify()
            self.rows[index] = saved
        for change in (dict(travel_ms=35001), dict(moving_cars=3), dict(crossing_cars=0)):
            self.rows[-2] = final | change
            self.assertEqual(self.verify()["verdict"], "FAIL")

    def test_stop_tracks_nearest_vehicles_before_recovery(self):
        car = dict(kind="vehicle", id=17, ahead=10, right=2)
        sample = dict(event="progress", game_ms=1100, speed_mps=7, target_mps=3, nearby=[car])
        rows = [sample | dict(game_ms=10), sample,
                sample | dict(event="stalled", game_ms=3000, speed_mps=0, decision=5, nearby=[car | dict(ahead=5)],
                              candidates=[[1, 1], [0, 5], [2, 4]]),
                sample | dict(event="emergency reposition", game_ms=5000, nearby=[])]
        stop = traffic_stop(rows)["stop"]
        self.assertEqual(stop["candidates"]["left"]["conflict"], "rear")
        self.assertEqual([r["ahead_right"]["vehicle:17"] for r in stop["history"]], [[10, 2], [5, 2]])
        self.assertEqual(stop["history"][-1]["decision"], "queue")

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
        self.rows.insert(-2, self.rows[-4] | dict(game_ms=1100, officer={"handle": 3, "pos": [0.0, 0.0, 13.5]}))
        self.assertEqual(self.verify()["verdict"], "PASS")
        # Restarted walk from a new origin must satisfy the full distance from that origin.
        self.rows[-3] = self.rows[-3] | dict(officer={"handle": 3, "pos": [1.0, 0.0, 13.5]})
        with self.assertRaisesRegex(ValueError, "disagrees"):
            self.verify()
        self.rows[-2] = self.rows[-2] | dict(officer={"handle": 3, "pos": [2.6, 0.0, 13.5]})
        self.assertEqual(self.verify()["verdict"], "PASS")

    def test_patrol_rejects_stationary_substituted_and_non_finite_positions(self):
        # Stationary coordinates with positive reported walk_m.
        self.rows[-2] = self.rows[-2] | dict(officer={"handle": 3, "pos": [0.0, 0.0, 13.5]}, walk_m=1.68677)
        with self.assertRaisesRegex(ValueError, "disagrees"):
            self.verify()
        # Substituted officer handle on either endpoint.
        self.rows[-2] = self.rows[-2] | dict(officer={"handle": 3, "pos": [1.6, 0.0, 13.5]}, walk_m=1.6)
        self.rows[-3] = self.rows[-3] | dict(officer={"handle": 99, "pos": [0.0, 0.0, 13.5]})
        with self.assertRaisesRegex(ValueError, "assigned officer"):
            self.verify()
        self.rows[-3] = self.rows[-3] | dict(officer={"handle": 3, "pos": [0.0, 0.0, 13.5]})
        self.rows[-2] = self.rows[-2] | dict(officer={"handle": 99, "pos": [1.6, 0.0, 13.5]})
        with self.assertRaisesRegex(ValueError, "assigned officer"):
            self.verify()
        # Non-finite coordinates.
        self.rows[-2] = self.rows[-2] | dict(officer={"handle": 3, "pos": [float("nan"), 0.0, 13.5]})
        with self.assertRaisesRegex(ValueError, "non-finite"):
            self.verify()
        # Walk start before retirement does not count.
        self.rows[-2] = self.rows[-2] | dict(officer={"handle": 3, "pos": [1.6, 0.0, 13.5]})
        start_row = self.rows.pop(-3)
        self.rows.insert(5, start_row)
        with self.assertRaisesRegex(ValueError, "missing sustained patrol"):
            self.verify()

    def test_duplicate_assignment(self):
        self.rows.insert(3, self.rows[2])
        with self.assertRaisesRegex(ValueError, "duplicate"):
            self.verify()

    def test_empty_script_slot_above_stuck_foot_patrol_is_not_recovery(self):
        self.rows[-2].update(slots=[-1, -1, -1, -1, 203], move=1, walk_m=0)
        with self.assertRaisesRegex(ValueError, "patrol"):
            self.verify()
