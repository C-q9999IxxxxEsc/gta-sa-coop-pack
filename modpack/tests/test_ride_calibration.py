import json
import math
from pathlib import Path
import tempfile
import unittest

from tools.gameplay_tests import ride_calibration as calibration
from tools.gameplay_tests.ask_for_ride import CALIBRATIONS, verify_calibration
from tools.gameplay_tests.temporal import Violation


class CalibrationMeasurements(unittest.TestCase):
    def test_pulses_use_applied_controls_and_previous_wheel_state(self):
        rows = [dict(vel_mps=[0, v, 0], brake=b, dt_s=.04, wheel_state=[w]*4)
                for v, b, w in [(20, 0, 0), (19, 1, 3), (18, 1, 3), (18, 0, 0), (17, 1, 3)]]
        result = calibration.braking(rows)
        self.assertEqual(result["onset"]["ticks"], 2)
        self.assertEqual(result["onset"]["prior_locked"], 0)
        self.assertEqual(result["continued"]["prior_locked"], 1)
        self.assertAlmostEqual(result["continued"]["loss_mps2"]["median"], 25-.361)

    def test_signed_velocity_and_rear_axle_motion(self):
        row = dict(heading_rad=math.pi/2, vel_mps=[4, -1.74265, 0], wheel_state=[0]*4)
        self.assertAlmostEqual(calibration.forward(row), -4)
        rows = [dict(row, steer_rad=s, yaw_rad_s=y, dt_s=t)
                for s, y, t in [(1, 1, .04), (-1, 1, .033), (-1, -1, .047), (1, -1, .033)]]
        result = calibration.steering(rows)
        self.assertEqual(result["reversals"], 2)
        self.assertEqual(result["responded"], 1)
        self.assertAlmostEqual(result["yaw_reversal_ms"]["median"], 80)
        self.assertAlmostEqual(result["rear_lateral_mps"]["maximum"], 2*1.74265)

    def test_grade_uses_powered_phase_and_full_distance(self):
        rows = [dict(pos=[0, 0, 0], vel_mps=[0, 0, 0], gas=0),
                dict(pos=[0, 4, 3], vel_mps=[0, 8, 6], gas=1, dt_s=1),
                dict(pos=[0, 8, 4], vel_mps=[0, 6, 0], gas=0)]
        result = calibration.incline(rows)
        self.assertEqual(result["end_speed_mps"], 10)
        self.assertEqual(result["path_m"], 5)
        self.assertEqual(result["net_mps2"], 10)
        self.assertEqual(result["gravity_corrected_mps2"], 22)

    def test_reverse_cutoff_uses_pre_step_speed(self):
        rows = [dict(ms=i*40, dt_s=.04, gas=-1 if i < 5 else 0, heading_rad=0, vel_mps=[0, -v, 0])
                for i, v in enumerate([10, 10.4, 10.8, 11.2, 11.195, 0])]
        result = calibration.reverse_response(rows)
        self.assertEqual(result["thrust_cutoff_bracket_mps"], [10.8, 11.2])
        self.assertEqual(result["stop_ms"], 40)

    def test_grade_evidence_rejects_missing_ticks_and_wrong_direction(self):
        scenario = "ask-for-ride/grade-calibration"
        result = dict(run_id="test", scenario=scenario)
        rows = []
        for i, name in enumerate(CALIBRATIONS[scenario]):
            for t in range(50):
                rows.append(dict(run_id="test", trial=name, dt_s=.04, game_ms=i*3000+t*40,
                                 pos=[0, t*.5, t*(.1 if name.startswith("up") else -.1)],
                                 vel_mps=[0, 10 if t else 0, 0], gear=2, wheel_state=[0]*4,
                                 gas=1 if name.endswith("full") else .65))
        final = dict(elapsed_ms=12000, event="complete", samples=len(rows), trials=4)
        with tempfile.TemporaryDirectory() as root:
            path = Path(root)

            def verify():
                (path/"calibration.jsonl").write_text("\n".join(map(json.dumps, rows)), encoding="utf-8")
                verify_calibration(path, result, final)

            verify()
            rows[5]["dt_s"] = .06
            with self.assertRaisesRegex(Violation, "uphill-full-continuity"):
                verify()
            rows[5]["dt_s"] = .04
            rows[-1]["pos"][2] = 5
            with self.assertRaisesRegex(Violation, "downhill-partial-rise"):
                verify()
