from dataclasses import replace
import json
import math
import tempfile
import unittest
from pathlib import Path

from tools.gameplay_tests import ride_predict as rp
from tools.gameplay_tests.ride_snapshot import Recording
from tools.gameplay_tests.ride_world import viewer
from tools.gameplay_tests.ride_paths import generator


class WorldPredictionTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.summary = dict(run_id="predtest", scenario="ask-for-ride/downtown", verdict="PASS", actual="arrived")
        self.write("summary.json", self.summary)
        veh = dict(run_id="predtest", model=445, name="admiral", bounds=[[-1, -2.5, -0.8], [1, 2.5, 0.9]],
                   subclass=0, mass_kg=1650, wheelbase_m=2.8, steering_lock_deg=30)
        ped = dict(run_id="predtest", model=7, name="male01", bounds=None)
        self.write("profiles.json", {445: veh, 7: ped})
        # Two-way north link 100 (1 fwd, 1 opp => lane 0 at x=+2.7), turning west onto link 101 at y=20
        self.write("links.json", {
            100: dict(anchor_xy=[0, 5], endpoint=1, direction_xy=[0, 1], width_byte=0, raw_flags=[9, 0, 0]),
            101: dict(anchor_xy=[-15, 20], endpoint=2, direction_xy=[-1, 0], width_byte=0, raw_flags=[9, 0, 0]),
            102: None,
        })
        nodes = [dict(id=0, pos=[0, 0, 0]), dict(id=1, pos=[0, 20, 0])]
        self.write("roads.jsonl", [dict(**n, asset_flags=0, class_hint=None, traffic_level=0,
                                        speed_limit_mps=None, road_width_m=None, exits=[]) for n in nodes])
        self.write("routes.jsonl", [dict(run_id="predtest", route=1, target=[0, 20], reach=1, nodes=nodes)])

        rows = []
        # 25 frames at 50 ms intervals (1.2 s)
        for i in range(25):
            t = i * 50
            dt = t / 1000.0
            ego = dict(id=1, model=445, pos=[-10, 0, 0], heading_rad=0, vel_mps=[0, 0, 0], turn_rad_s=[0, 0, 0],
                       steer_rad=0, gas=0, brake=0, health=1000, driver=1, siren=0, status=3)
            # STATUS_SIMPLE vehicle moving north along lane 0 at 10 m/s true (reported 8.37 m/s)
            v_move = dict(id=10, model=445, pos=[2.7, 10.0 * dt, 0], heading_rad=0, vel_mps=[0, 8.37, 0],
                          turn_rad_s=[0, 0, 0], steer_rad=0, gas=0, brake=0, health=1000, driver=1, siren=0,
                          status=2, autopilot_raw=dict(link=100, lane=0, next_link=101, next_lane=0))
            # Parked car
            v_park = dict(id=11, model=445, pos=[8.0, 4.0, 0], heading_rad=0, vel_mps=[0, 0, 0],
                          turn_rad_s=[0, 0, 0], steer_rad=0, gas=0, brake=0, health=1000, driver=0, siren=0, status=4)
            # Walking pedestrian
            p_walk = dict(id=10, model=7, pos=[6.0, 1.4 * dt, 0], heading_rad=0, vel_mps=[0, 1.4, 0],
                          turn_rad_s=[0, 0, 0], player=0)
            rows.append(dict(
                run_id="predtest", frame=i, game_ms=1000 + t, elapsed_ms=t, dt_s=0.05, version=1, route=1,
                ego=ego, vehicles=[v_move, v_park], pedestrians=[p_walk], objects=[],
                coverage=dict(vehicles_m=100, pedestrians_m=60, objects_m=60, objects_at_capacity=0),
                command=dict(decision=0, target_mps=10, steer_rad=0, gas=0, brake=0, handbrake=0, recovery=0),
            ))
        self.write("world.jsonl", rows)

    def write(self, name, obj):
        text = "\n".join(map(json.dumps, obj)) if name.endswith(".jsonl") else json.dumps(obj)
        (self.folder / name).write_text(text, encoding="utf-8")

    def test_enriched_navigation_hints_and_track_segmentation(self):
        rec = Recording(self.folder)
        snaps = list(rec.snapshots())
        hint0 = snaps[0].vehicles[0].autopilot_hints[0]
        self.assertEqual(hint0.anchor_xy, (0, 5))
        self.assertEqual(hint0.direction_xy, (0, 1))
        self.assertEqual((hint0.forward_lanes, hint0.opposite_lanes), (1, 1))
        self.assertEqual(hint0.median_half_width_m, 0.0)

        for jump, length in ((0, 25), (50, 10)):
            moved = []
            for i, snap in enumerate(snaps):
                car = snap.vehicles[0]
                pose = car.motion.pose
                x, y, z = pose.position
                pose = replace(pose, position=type(pose.position)(x + (jump if i >= 10 else 0), y, z))
                car = replace(car, motion=replace(car.motion, pose=pose))
                moved.append(replace(snap, vehicles=(car, *snap.vehicles[1:])))
            seg, idx = rp.build_ground_truth_segments(moved)[(0, 10, 0)]
            self.assertEqual((len(seg), idx), (length, 0))

    def test_native_predict_causality_and_viewer_overlay(self):
        from tools import build
        if not build.CXX.exists():
            self.skipTest("requires repository llvm-mingw")
        snaps = list(Recording(self.folder).snapshots())
        batch_full = rp.run_batch(snaps, ["cp", "cv_raw", "cv_hist", "cv_cal", "ctra"],
                                  horizon_sec=3.0, dt_sec=0.2, stride=1)
        batch_prefix = rp.run_batch(snaps[:10], ["cp", "cv_raw", "cv_hist", "cv_cal", "ctra"],
                                    horizon_sec=3.0, dt_sec=0.2, stride=1)
        # Strict causality: predictions at frame 9 must be bit-identical whether future frames exist or not
        for m in ("cp", "cv_raw", "cv_hist", "cv_cal", "ctra"):
            self.assertEqual(batch_full[9][1][m][1], batch_prefix[9][1][m][1])

        # The history corrects the reported 8.37 m/s, and the game's model keeps the car in its lane.
        car = next(a for a in batch_full[5][1]["ctra"][1] if a.kind == 0 and a.handle == 10)
        self.assertAlmostEqual(car.modes[0].samples[-1].x, 2.7, places=3)
        self.assertAlmostEqual(car.modes[0].samples[-1].y, 32.5, delta=.1)

        # Verify viewer embeds prediction overlay cleanly alongside path generators
        with generator() as gen:
            html = viewer(self.folder, self.summary, generate=gen)
            text = html.read_text(encoding="utf-8")
            self.assertIn('"prediction":', text)


if __name__ == "__main__":
    unittest.main()
