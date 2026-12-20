import json
import math
import tempfile
import unittest
from dataclasses import FrozenInstanceError, replace
from pathlib import Path

from tools.gameplay_tests import ride_snapshot as replay
from tools.gameplay_tests.ride_model import Bounds, Lane, Motion, RoadLink, Route, Vec3, Waypoint
from tools.gameplay_tests.ride_paths import Overrides, generator
from tools.gameplay_tests.ride_world import viewer


def node(key, x, y, z=0):
    return Waypoint(key, Vec3(x, y, z), 0, None, 0, None, None, ())


class SnapshotGeometryTests(unittest.TestCase):
    def test_signed_velocity_and_asymmetric_box_facing_west(self):
        pose = replay.pose(dict(pos=[10, 4, 2], heading_rad=math.pi / 2))
        motion = Motion(pose, Vec3(3, -4, 0), Vec3(0, 0, 0))
        self.assertEqual(motion.speed_mps, 5)
        self.assertAlmostEqual(motion.body_velocity_mps.x, -4)
        self.assertAlmostEqual(motion.body_velocity_mps.y, -3)
        bounds = Bounds(Vec3(-1, -3, -1), Vec3(1, 2, 1))
        self.assertEqual(bounds.size, (2, 5, 2))
        corners = bounds.corners(pose)
        self.assertEqual(len(set(corners)), 8)
        self.assertAlmostEqual(min(v.x for v in corners), 8)
        self.assertAlmostEqual(max(v.x for v in corners), 13)
        for actual, expected in zip(pose.local_point(corners[0]), bounds.minimum):
            self.assertAlmostEqual(actual, expected)

    def test_match_before_preview_on_slope_under_bridge(self):
        route = Route(1, 1, (0, 20), 1, (node(1, 0, 0, 18), node(2, 0, 10, 18),
                                         node(3, 0, 0), node(4, 0, 10, 10), node(5, 0, 20, 10)))
        road = route.ahead(Vec3(2, 5, 6), 1)
        self.assertEqual(road.match.segment_index, 2)
        self.assertEqual(road.match.projected, (0, 5, 5))
        self.assertEqual(road.match.lateral_m, 2)
        self.assertEqual(road.match.elevation_error_m, 1)
        self.assertAlmostEqual(road.available_m, math.sqrt(50))
        self.assertEqual(road.waypoints, route.nodes[2:4])
        self.assertTrue(road.truncated)
        self.assertEqual(road.segments, (None,))
        self.assertIsNone(route.project(Vec3(0, 5, 50)))
        self.assertIsNone(route.project(Vec3(50, 5, 5)))
        with self.assertRaises(ValueError):
            route.ahead(Vec3(0, 0, 0), 0)

    def test_route_identity_and_cleared_gps(self):
        nodes = {k: node(k, k, 0) for k in range(5)}
        rows = [dict(route=i, target=[4, 0], reach=1, nodes=[dict(id=k, pos=nodes[k].position) for k in ids])
                for i, ids in enumerate(((0, 1, 2, 4), (1, 2, 4), (1, 3, 4), (3, 4), ()), 1)]
        routes = replay.routes(rows, nodes)
        self.assertEqual([r.revision for r in routes.values()], [1, 1, 2, 2, 3])
        cleared = routes[5].ahead(Vec3(4, 0, 0), 4)
        self.assertIsNone(cleared.match)
        self.assertIsNone(cleared.available_m)
        self.assertFalse(cleared.waypoints)
        self.assertEqual(routes[2].project(Vec3(1.5, 1, 0)).lateral_m, -1)

    def test_flow_uses_native_directions(self):
        def link(*directions):
            lanes = tuple(Lane(i, d, (0, 0), 0) for i, d in enumerate(directions))
            return RoadLink(1, Vec3(0, 1, 0), 2, 1, (0, 1), lanes or None)

        self.assertEqual(link(1, 1).lane_counts, (2, 0))
        self.assertEqual(link(1, 1).flow, "one_way")
        self.assertEqual(link(-1).flow, "opposite_only")
        self.assertEqual(link(1, -1).flow, "two_way")
        self.assertIsNone(link().lane_counts)
        self.assertIsNone(link().flow)


class SnapshotReplayTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.summary = dict(run_id="sample", scenario="downtown", verdict="PASS", actual="arrived")
        self.write("summary.json", self.summary)
        vehicle = dict(run_id="sample", model=445, name="admiral", bounds=[[-1, -3, -1], [1, 2, 1]],
                       subclass=0, mass_kg=1650, wheelbase_m=3.48, steering_lock_deg=30)
        self.write("profiles.json", {445: vehicle, 10: dict(run_id="sample", model=10, name="ped", bounds=None)})
        self.write("links.json", {10: dict(anchor_xy=[500, 300]), 11: None})
        nodes = [dict(id=i, pos=[0, i * 10, 0]) for i in range(2)]
        self.write("roads.jsonl", [dict(**n, asset_flags=0, class_hint=None, traffic_level=0, speed_limit_mps=None,
                                       road_width_m=None, exits=[]) for n in nodes])
        self.write("routes.jsonl", [dict(run_id="sample", route=1, target=[0, 10], reach=1, nodes=nodes)])
        moving = dict(id=30, model=10, pos=[1, 3, 1], heading_rad=0, vel_mps=[0, 4, 0], turn_rad_s=[0, 0, 0])
        car = dict(moving, model=445, id=1, steer_rad=.1, gas=.4, brake=0, health=1000, driver=1, siren=0, status=3,
                   autopilot_raw=dict(link=10, lane=1, next_link=11, next_lane=0))
        self.rows = [dict(run_id="sample", frame=i, game_ms=1000+t, elapsed_ms=t, version=1, route=1, ego=car,
                          vehicles=[dict(car, id=30)], pedestrians=[dict(moving, player=0)], objects=[],
                          coverage=dict(vehicles_m=100, pedestrians_m=60, objects_m=60, objects_at_capacity=0),
                          command=dict(decision=5, target_mps=7, gas=1)) for i, t in enumerate((0, 47, 111))]
        self.write("world.jsonl", self.rows)

    def write(self, name, obj):
        text = "\n".join(map(json.dumps, obj)) if name.endswith(".jsonl") else json.dumps(obj)
        (self.folder / name).write_text(text, encoding="utf-8")

    def test_offline_snapshot_is_immutable_and_deterministic(self):
        recording = replay.Recording(self.folder)
        first, second, third = recording.snapshots()
        self.assertEqual([s.delta_ms for s in (first, second, third)], [None, 47, 64])
        self.assertIs(first.ego.profile, third.vehicles[0].profile)
        self.assertEqual(first.vehicles[0].handle, first.pedestrians[0].handle)
        self.assertIsNone(first.pedestrians[0].model.bounds)
        self.assertEqual(first.ego.gas, .4)
        self.assertAlmostEqual(first.ego.profile.steering_lock_rad, math.pi / 6)
        self.assertIsNone(first.ego.profile.max_lateral_mps2)
        self.assertIsNone(first.ego.autopilot_hints[1].anchor_xy)
        self.assertEqual(first.road.match.projected, (0, 3, 0))
        self.assertEqual(first, next(recording.snapshots()))
        with self.assertRaises(FrozenInstanceError):
            first.ego.profile.mass_kg = 0
        self.rows[0]["command"] = dict(decision=2, target_mps=0)
        self.assertEqual(first, recording.snapshot(self.rows[0]))

    def test_export_and_viewer_without_game_assets(self):
        stats = replay.replay(self.folder, frame=2)
        self.assertEqual(stats["matched"], 3)
        self.assertEqual(stats["segments_without_lanes"], 3)
        data = json.loads((self.folder / "snapshot-2.json").read_text())
        self.assertEqual(data["ego"]["profile"]["length_m"], 5)
        self.assertEqual(data["ego"]["motion"]["speed_mps"], 4)
        self.assertNotIn("command", data)
        self.assertIn('"projected":[0.0,3.0,0.0]', viewer(self.folder, self.summary).read_text(encoding="utf-8"))
        with self.assertRaisesRegex(ValueError, "no such frame"):
            replay.replay(self.folder, frame=3)

    def test_native_generator_round_trip_and_overlay(self):
        from tools import build
        if not build.CXX.exists():
            self.skipTest("requires repository llvm-mingw")
        nodes = [json.loads(line) for line in (self.folder / "roads.jsonl").read_text().splitlines()]
        lane = dict(index=0, direction=1, center_xy=[2, 5], offset_m=2)
        nodes[0]["exits"].append(dict(to=1, pos=[0, 10, 0], link=7, length_m=10,
                                     navigation=dict(direction_xy=[0, 1], lanes=[lane])))
        self.write("roads.jsonl", nodes)
        first, second, _ = replay.Recording(self.folder).snapshots()
        with generator() as generate:
            fan, _ = generate(first)
            self.assertEqual(len(fan), 15)
            self.assertEqual(len({p.samples for p in fan}), 15)
            empty = replace(first.road, match=None, waypoints=(), target_xy=(100, 100), available_m=None)
            other = replace(first, road=empty, vehicles=(), pedestrians=(), frame=124,
                            ego=replace(first.ego, autopilot_hints=(), gas=0, brake=1))
            self.assertEqual(generate(other)[0], fan)
            changed, _ = generate(second, Overrides(turn_degrees=(20, 40, 60, 80)))
            self.assertNotEqual(changed[1].samples, fan[1].samples)
            paths, _ = generate(first, spline=True)
            self.assertEqual(len(paths), 3)  # all transitions meet the short preview limit
            start, *_, end = paths[1].points()
            self.assertEqual(start[:4], (1, 3, 1, 0))
            self.assertAlmostEqual(start[4], math.tan(.1)/3.48)
            self.assertAlmostEqual(end[0], 2, places=4)
            self.assertAlmostEqual(end[1], 10, places=4)
            alternate, _ = generate(second, Overrides(lateral_step_m=.25, spacing_m=.25), spline=True)
            self.assertEqual(alternate[0].offset, -.25)
            self.assertGreater(len(alternate[0].samples), len(paths[0].samples))
            self.assertEqual(generate(first)[0], fan)
            local, _, graph = generate(first, local=True)
            self.assertTrue(graph["nodes"])
            self.assertTrue(graph["edges"])
            self.assertTrue(any(p.occupied for p in local))
            self.assertEqual(generate(other, local=True)[0], ())
            html = viewer(self.folder, self.summary, generate=generate)
            self.assertEqual(html.name, "paths.html")
            self.assertIn('"id":"0:-1:0"', html.read_text(encoding="utf-8"))
            self.assertIn('"id":"turn:4"', html.read_text(encoding="utf-8"))
            self.assertIn('"id":"follow:0"', html.read_text(encoding="utf-8"))
