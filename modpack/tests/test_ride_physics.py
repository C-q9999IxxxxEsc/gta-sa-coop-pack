import json
import math
from pathlib import Path
import tempfile
import unittest

from tools import build
from tools.gameplay_tests import ride_drift, ride_physics, ride_world


class PhysicsReplayTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.directory = Path(temp.name)
        self.summary = dict(run_id="sample", scenario="ask-for-ride/downtown-junction",
                            verdict="PASS", actual="arrived")
        self.rows = []
        for i, t in enumerate((0, 33, 80, 113, 160, 193, 240)):
            self.rows.append(dict(run_id="sample", elapsed_ms=t, command=dict(gas=1),
                                  ego=dict(id=1, model=445, pos=[0, .01*t, 0], heading_rad=0,
                                           vel_mps=[0, 10, 0], turn_rad_s=[0, 0, 0],
                                           steer_rad=0, gas=0, brake=0)))

    def write(self, name="world.jsonl"):
        (self.directory/name).write_text("\n".join(map(json.dumps, self.rows)), encoding="utf-8")

    def test_interpolate_across_heading_wrap(self):
        result = ride_physics.interpolate((0, 0, math.pi-.1, 3), (2, 4, .1-math.pi, 5), .5)
        self.assertAlmostEqual(result[2], math.pi)
        self.assertEqual(result[:2], [1, 2])
        self.assertEqual(result[3], 4)

    def test_errors_are_relative_to_endpoint_body_axes(self):
        error = ride_drift.residual((2, 4, math.pi/2+math.tau, 7), (0, 0, math.pi/2, 10))
        self.assertAlmostEqual(error["forward_m"], -2)
        self.assertAlmostEqual(error["right_m"], 4)
        self.assertAlmostEqual(error["heading_deg"], 0)
        self.assertEqual(error["speed_mps"], -3)

    def test_missing_tick_with_dt_is_still_sparse(self):
        for i, row in enumerate(self.rows):
            row["dt_s"] = .033 if i%2 else .047
        self.write()
        samples = list(ride_physics.ticks(self.directory, "sample"))
        self.assertTrue(ride_physics.every_tick(samples))
        del samples[2]
        self.assertFalse(ride_physics.every_tick(samples))

    def test_brake_measurements_exclude_damage_and_resets(self):
        for i, row in enumerate(self.rows):
            row.update(dt_s=.033 if i%2 else .047, control_segment=int(i>=4))
            row["ego"].update(brake=int(i>0), vel_mps=[0, 10-i, 0],
                              health=1000 if i<3 else 995, steer_rad=.3 if i>=5 else 0)
        self.write()
        measured = ride_drift.braking(ride_physics.ticks(self.directory, "sample"))
        self.assertEqual(measured["onset"]["count"], 1)
        self.assertEqual(measured["continued"]["count"], 1)
        self.assertAlmostEqual(measured["onset"]["deceleration_mps2"]["median"], 1/.033-.1)

    def test_invalid_telemetry(self):
        for row, key, value in ((self.rows[1], "elapsed_ms", 0), (self.rows[2], "dt_s", -1),
                                (self.rows[0]["ego"], "gear", 6), (self.rows[0]["ego"], "wheel_state", [3]*3),
                                (self.rows[0]["ego"], "wheel_state", [0, 0, 4, 0])):
            with self.subTest(key=key):
                old = row.copy()
                row[key] = value
                self.write()
                with self.assertRaises(ValueError):
                    list(ride_physics.ticks(self.directory, "sample"))
                row.clear()
                row.update(old)

    @unittest.skipUnless(build.CXX.exists(), "requires repository llvm-mingw")
    def test_incident_uses_intervening_commands_and_only_start_profile(self):
        self.rows = [dict(self.rows[0], elapsed_ms=i*100, game_ms=1000+i*100) for i in range(2)]
        self.write()
        def command(ms, brake):
            return dict(game_ms=ms, steer_rad=0, brake=brake, gas=0, handbrake=False, override_accepted=True)
        timeline = [dict(run_id="sample", game_ms=1000, ticks=[command(1000, .5), command(1040, 0)]),
                    dict(run_id="sample", game_ms=1100, ticks=[command(1100, 1)])]
        # A recorded brake coefficient is usable even without a transmission.
        (self.directory/"profiles.json").write_text(json.dumps({"445": dict(brake_coefficient=.002)}))
        def speed():
            (self.directory/"decisions.jsonl").write_text("\n".join(map(json.dumps, timeline)))
            samples = list(ride_physics.ticks(self.directory, "sample"))
            return next(ride_physics.replay(samples, ride_physics.simulator()))[0][0][3]
        first = speed()
        self.assertAlmostEqual(first, 9.48, delta=.01)
        timeline[1]["ticks"][0]["brake"] = 0
        self.assertEqual(first, speed())
        timeline[0]["ticks"][1]["brake"] = .5
        self.assertAlmostEqual(speed(), 8.99, delta=.01)
        timeline[0]["ticks"][0]["override_accepted"] = False
        self.assertGreater(speed(), first)
        timeline[0]["ticks"][0]["override_accepted"] = True
        timeline[0]["ticks"][1]["game_ms"] = 1101
        with self.assertRaisesRegex(ValueError, "timing"):
            speed()

    @unittest.skipUnless(build.CXX.exists(), "requires repository llvm-mingw")
    def test_old_player_commands_are_narrowed_once(self):
        self.rows = [dict(self.rows[0], elapsed_ms=i*40, game_ms=1000+i*40,
                          ego=dict(self.rows[0]["ego"], vel_mps=[0, 28, 0], steer_rad=.03)) for i in range(6)]
        accepted = True

        def heading(version, status, steer=.1):
            (self.directory/"summary.json").write_text(json.dumps(dict(recording_version=version)))
            for row in self.rows:
                row["ego"]["status"] = status
            self.write()
            (self.directory/"decisions.jsonl").write_text("\n".join(json.dumps(dict(
                run_id="sample", game_ms=row["game_ms"], ticks=[dict(
                    game_ms=row["game_ms"], steer_rad=steer, gas=0, brake=0, handbrake=False,
                    override_accepted=accepted)])) for row in self.rows))
            samples = list(ride_physics.ticks(self.directory, "sample"))
            return next(ride_physics.replay(samples, ride_physics.simulator()))[-1][0][2]

        full = heading(11, 0)
        self.assertLess(heading(10, 0), .6*full)
        self.assertEqual(heading(10, 3), full)  # an NPC drove
        # A refused command leaves the angle read back from the car, which GTA had already narrowed.
        accepted = False
        self.assertEqual(heading(10, 0), heading(11, 0))

    def test_invalid_gear_table(self):
        self.write()
        for profile in (dict(gear_count=6), dict(transmission_gears=[[0, 0, 0]]*5)):
            (self.directory/"profiles.json").write_text(json.dumps({"445": profile}))
            with self.assertRaisesRegex(ValueError, "gear table"):
                list(ride_physics.ticks(self.directory, "sample"))

    @unittest.skipUnless(build.CXX.exists(), "requires repository llvm-mingw")
    def test_axle_rollouts_use_only_start_telemetry(self):
        def replay():
            self.write()
            frames = [{} for _ in self.rows]
            ride_physics.analyze(self.directory, self.summary, frames)
            return frames[0]["physics"][::2]

        for row in self.rows:
            row["ego"].update(gear=2, wheel_state=[0]*4, vel_mps=[0, 17, 0], gas=1)
        first = self.rows[0]["ego"]
        second = replay()
        for row in self.rows[1:]:
            row["ego"].update(gear=0, wheel_state=[3]*4, vel_mps=[4, 2, 1], forward_z=.2, turn_rad_s=[0, 0, .4])
        self.assertEqual(second, replay())
        first["gear"] = 3
        self.assertLess(replay()[0][3], second[0][3])
        first["vel_mps"][0] = 2
        self.assertNotEqual(replay()[0][2], 0)
        first["vel_mps"][0] = 0
        for row in self.rows[1:]:
            row["ego"].update(gas=0, brake=1)
        onset = replay()
        first["wheel_state"] = [3]*4
        self.assertGreater(replay()[0][3], onset[0][3])
        first["forward_z"] = .15
        self.assertLess(replay()[0][3], onset[0][3])

    @unittest.skipUnless(build.CXX.exists(), "requires repository llvm-mingw")
    def test_native_samples_use_end_controls_no_future_state_and_no_reset_crossing(self):
        def replay():
            self.write()
            frames = [{} for _ in self.rows]
            report = ride_physics.analyze(self.directory, self.summary, frames)
            return report, [f["physics"] for f in frames]

        report, traces = replay()
        self.assertFalse(report["every_tick"])
        self.assertEqual(report["moving"][100]["count"], 4)
        self.assertEqual(traces[0][1], [0, 1, 0, 10])
        self.assertEqual(traces[-1], [])
        self.assertEqual((report, traces), replay())
        self.rows[0]["ego"]["brake"] = 1
        self.rows[1]["ego"].update(pos=[50, 20, 1], vel_mps=[0, 3, 0])
        self.assertEqual(replay()[1][0], traces[0])
        self.rows[1]["ego"]["brake"] = 1
        self.assertLess(replay()[1][0][0][3], traces[0][0][3])
        for row in self.rows[3:]:
            row["control_segment"] = 1
        report, traces = replay()
        self.assertEqual(report["moving"][100]["count"], 1)
        self.assertFalse(any(traces[:3]))

    @unittest.skipUnless(build.CXX.exists(), "requires repository llvm-mingw")
    def test_slope_comparison_uses_only_start_route_and_past_elevations(self):
        self.rows = [dict(self.rows[0], elapsed_ms=i*40, dt_s=.04, route=0 if i == 0 else 1,
                          ego=dict(self.rows[0]["ego"], pos=[0, .4*i, 0])) for i in range(20)]
        self.write()
        routes = [dict(run_id="sample", route=i, nodes=[dict(pos=[0, 0, 0]), dict(pos=[0, 20, z])])
                  for i, z in enumerate((4, -4))]

        def replay():
            (self.directory/"routes.jsonl").write_text("\n".join(map(json.dumps, routes)), encoding="utf-8")
            return list(ride_drift.windows(self.directory, "sample"))[0]["results"]

        measured = replay()
        self.assertEqual(measured["held"], measured["flat"])
        self.assertEqual(measured["held"], measured["measured-grade"])
        self.assertEqual(measured["held"], measured["measured-surface"])
        self.assertLess(measured["route-grade"]["speed_mps"], measured["held"]["speed_mps"])
        routes[1]["nodes"] = []
        self.rows[4]["ego"]["pos"][2] = .4
        self.rows[4]["ego"]["vel_mps"] = [0, 1, 0]
        self.write()
        changed = replay()
        self.assertEqual(changed["route-grade"], measured["route-grade"])
        self.assertEqual(changed["route-surface"], measured["route-surface"])
        self.assertNotEqual(changed["measured-grade"], measured["measured-grade"])
        routes[0]["nodes"] = []
        self.assertEqual(replay()["route-grade"], measured["held"])

    @unittest.skipUnless(build.CXX.exists(), "requires repository llvm-mingw")
    def test_viewer_replays_match_drift_report(self):
        self.rows = [dict(self.rows[0], elapsed_ms=i*40, dt_s=.04, route=0,
                          ego=dict(self.rows[0]["ego"], pos=[0, .4*i, .04*i],
                                   health=1000 if i < 10 else 990)) for i in range(20)]
        self.write()
        nodes = [dict(pos=[0, 0, 0]), dict(pos=[0, 20, 2])]
        (self.directory/"routes.jsonl").write_text(json.dumps(dict(run_id="sample", route=0, nodes=nodes)))
        cases = list(ride_drift.windows(self.directory, "sample"))
        self.assertAlmostEqual(cases[0]["height_change_m"], .5)
        self.assertEqual(cases[0]["damage"], 10)
        expected = ride_drift.summarize(cases)
        frames = [{} for _ in self.rows]
        for mode, field in ((None, "physics"), ("route-grade", "routePhysics"), ("route-surface", "surfacePhysics")):
            result = ride_physics.analyze(self.directory, self.summary, frames, grade_mode=mode)
            self.assertEqual(result["moving"][500]["position_m"], expected["modes"][mode or "held"]["position_m"])
            self.assertEqual(len(frames[0][field]), 7 if mode else 14)

    @unittest.skipUnless(build.CXX.exists(), "requires repository llvm-mingw")
    def test_calibration_trials_are_independent(self):
        self.summary["scenario"] = "ask-for-ride/vehicle-calibration"
        self.rows = [dict(**row["ego"], trial="coast" if i < 3 else "partial", run_id="sample",
                          game_ms=row["elapsed_ms"]+400, dt_s=.033 if i%2 else .047, yaw_rad_s=0)
                     for i, row in enumerate(self.rows)]
        self.write("calibration.jsonl")
        data = ride_world.calibration_data(self.directory, self.summary)
        self.assertTrue(data["physics"]["every_tick"])
        self.assertEqual(data["physics"]["trials"]["coast"], {})
        self.assertEqual(data["physics"]["trials"]["partial"][100]["count"], 1)
        self.assertEqual(data["frames"][0]["physics"], [])
        self.assertEqual(data["frames"][3]["physics"][1], [0, 1, 0, 10])

        self.summary.update(scenario="ask-for-ride/response-calibration", tick_steering=True)
        for row in self.rows:
            row.update(gear=0, wheel_state=[3, 0, 3, 0], forward_z=-.1)
        self.write("calibration.jsonl")
        response = ride_world.calibration_data(self.directory, self.summary)
        self.assertEqual(response["schedule"], "equal tick steering")
        self.assertEqual(response["frames"][0]["gear"], 0)
        self.assertEqual(response["frames"][0]["wheels"], [3, 0, 3, 0])
        self.assertEqual(response["frames"][0]["forwardZ"], -.1)
