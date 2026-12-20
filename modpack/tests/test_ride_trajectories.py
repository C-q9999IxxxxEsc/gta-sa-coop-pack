import json
from dataclasses import replace
import math
import tempfile
import unittest
from pathlib import Path

from tools.gameplay_tests import ride_trajectories as rt
from tools.gameplay_tests import ride_sim
from tools.gameplay_tests.ride_paths import generator
from tools.gameplay_tests.ride_snapshot import Recording
from tools.gameplay_tests.ride_world import viewer


class TrajectoryPlanningTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.summary = dict(run_id="trajtest", scenario="ask-for-ride/downtown", verdict="PASS", actual="arrived")
        self.write("summary.json", self.summary)
        veh = dict(run_id="trajtest", model=445, name="admiral", bounds=[[-1.14, -2.93, -0.99], [1.15, 2.61, 0.87]],
                   subclass=0, mass_kg=1650, wheelbase_m=3.48, steering_lock_deg=30,
                   wheel_positions=dict(wheel_rf_dummy=[1.0, 1.74, 0], wheel_rb_dummy=[1.0, -1.74, 0]))
        self.write("profiles.json", {445: veh})
        self.write("links.json", {})
        # Straight two-segment north road with lane anchor at x=0
        nodes = []
        for i in range(4):
            exits = []
            if i < 3:
                exits.append(dict(
                    to=i + 1, pos=[0, (i + 1) * 40, 0], link=i + 1, length_m=40.0,
                    navigation=dict(direction_xy=[0, 1], lanes=[dict(index=0, direction=1, center_xy=[0, i * 40 + 20], offset_m=0)]),
                ))
            nodes.append(dict(id=i, pos=[0, i * 40, 0], asset_flags=0, class_hint="street",
                              traffic_level=1, speed_limit_mps=None, road_width_m=None, exits=exits))
        self.write("roads.jsonl", nodes)
        self.write("routes.jsonl", [dict(run_id="trajtest", route=1, target=[0, 120], reach=1,
                                         nodes=[dict(id=n["id"], pos=n["pos"]) for n in nodes])])

        rows = []
        for i in range(15):
            t = i * 50
            dt = t / 1000.0
            ego = dict(id=1, model=445, pos=[0, 12.0 * dt, 0], heading_rad=0, vel_mps=[0, 12.0, 0],
                       turn_rad_s=[0, 0, 0], steer_rad=0, gas=0.2, brake=0, health=1000, driver=1, siren=0, status=3)
            # Crossing vehicle heading west across y=25 around t=2.0s from frame 0
            crosser = dict(id=99, model=445, pos=[20.0 - 10.0 * dt, 25.0, 0], heading_rad=math.pi / 2,
                           vel_mps=[-10.0, 0, 0], turn_rad_s=[0, 0, 0], steer_rad=0, gas=0, brake=0,
                           health=1000, driver=1, siren=0, status=3)
            rows.append(dict(
                run_id="trajtest", frame=i, game_ms=1000 + t, elapsed_ms=t, dt_s=0.05, version=1, route=1,
                ego=ego, vehicles=[crosser], pedestrians=[], objects=[],
                coverage=dict(vehicles_m=100, pedestrians_m=60, objects_m=60, objects_at_capacity=0),
                command=dict(decision=0, target_mps=12, steer_rad=0, gas=0.2, brake=0, handbrake=0, recovery=0),
            ))
        self.write("world.jsonl", rows)

    def write(self, name, obj):
        text = "\n".join(map(json.dumps, obj)) if name.endswith(".jsonl") else json.dumps(obj)
        (self.folder / name).write_text(text, encoding="utf-8")

    def test_sim_route_keeps_approach_and_requires_connected_extension(self):
        rec = Recording(self.folder)
        first = next(rec.snapshots())
        route = rec.routes[1]
        rec.routes[1] = replace(route, nodes=route.nodes[:3])
        rec.routes[2] = replace(route, nodes=route.nodes[2:])
        self.assertIsNone(ride_sim.select_primary_route(rec, first))
        rec.routes[3] = replace(route, nodes=route.nodes[1:])
        self.assertEqual(ride_sim.select_primary_route(rec, first).nodes, route.nodes)

    def test_sim_config_overrides_are_validated_and_reach_native_planner(self):
        merged = ride_sim.merge_config_overrides(
            ride_sim.AGGRESSIVE_OVERRIDES,
            {"trajectory": {"desiredSpeedMps": 24.0}, "follow": {"speedKp": 3.2}},
        )
        self.assertEqual(merged["trajectory"]["hardPedMarginM"], -1.5)
        self.assertEqual(merged["trajectory"]["desiredSpeedMps"], 24.0)
        self.assertEqual(ride_sim.SIM_MODES["aggressive"][3], "aggressive")
        with self.assertRaises(ValueError):
            ride_sim.merge_config_overrides({}, {"trajectory": {"notASetting": 1.0}})
        with self.assertRaises(ValueError):
            ride_sim.merge_config_overrides({}, {"prediction": {"includePedestrians": 0}})

    def test_sim_clock_traffic_and_ground(self):
        from tools import build
        if not build.CXX.exists():
            self.skipTest("requires repository llvm-mingw")
        rec = Recording(self.folder)
        snaps = list(rec.snapshots())
        for i, snap in enumerate(snaps):
            snaps[i] = replace(snap, vehicles=(), elapsed_ms=40*i)
        # A vehicle appears at the ego's location at exactly one timestamp.
        actor = replace(snaps[1].ego, handle=22)
        snaps[1] = replace(snaps[1], vehicles=(actor,))
        raw = ride_sim.run_simulation(rec, snaps, mode_name="raw", max_sim_sec=1.)
        self.assertEqual(len(raw.steps), 26)
        self.assertAlmostEqual(raw.steps[0].z, .99, places=4)
        self.assertEqual(raw.steps[1].vehicles[0][1], 22)
        self.assertTrue(raw.steps[1].collision_flags & 2)
        self.assertEqual(raw.kpis["collision_events"], 1)
        self.assertFalse(raw.kpis["clean_on_time"])
        self.assertEqual(raw.kpis["unrecorded_sec"], .44)
        reactive = ride_sim.run_simulation(rec, snaps, max_sim_sec=1.)
        self.assertEqual(reactive.kpis["deferred_spawns"], 1)
        self.assertFalse(reactive.steps[1].vehicles)
        self.assertTrue(reactive.kpis["collision_free"])
        self.assertEqual(ride_sim._count_events([0,4,2,0,1], 7), 2)

        tuned = ride_sim.run_simulation(
            rec, snaps, mode_name="reactive", max_sim_sec=.2,
            config_overrides={"path": {"roadsideM": 9.0},
                              "trajectory": {"desiredSpeedMps": 4.0, "cornerBrakeMps2": 11.0,
                                             "wTracking": .25, "wSkid": 2.0}},
        )
        self.assertEqual(tuned.kpis["config_overrides"]["path"]["roadsideM"], 9.0)
        self.assertEqual(tuned.kpis["config_overrides"]["trajectory"]["desiredSpeedMps"], 4.0)
        self.assertEqual(tuned.kpis["config_overrides"]["trajectory"]["cornerBrakeMps2"], 11.0)
        self.assertEqual(tuned.kpis["config_overrides"]["trajectory"]["wTracking"], .25)
        self.assertEqual(tuned.kpis["config_overrides"]["trajectory"]["wSkid"], 2.0)

    def test_native_trajectory_planning_and_viewer_overlay(self):
        from tools import build
        if not build.CXX.exists():
            self.skipTest("requires repository llvm-mingw")
        snaps = list(Recording(self.folder).snapshots())
        plans_t1 = rt.run_batch(snaps, traj_model="envelope", pred_model="cv_raw", desired_speed_mps=12.5)
        plans_t2 = rt.run_batch(snaps, traj_model="axles", pred_model="cv_raw", desired_speed_mps=12.5)
        self.assertEqual(len(plans_t1), 15)
        self.assertEqual(len(plans_t2), 15)

        # Frame 0: crossing car #99 blocks center cruise around t=2.0s, but feasible yield/bypass exists
        fp0 = plans_t2[0]
        self.assertEqual(fp0.status, 0)  # FeasibleOptimal
        self.assertGreaterEqual(fp0.selected, 0)
        self.assertEqual(fp0.candidates[fp0.selected].violations, 0)
        rejected = [c for c in fp0.candidates if (c.violations & 4) and c.conflict_handle == 99]
        self.assertTrue(rejected)

        # Verify unified HTML viewer embeds trajectories cleanly
        with generator() as gen:
            html = viewer(self.folder, self.summary, generate=gen)
            text = html.read_text(encoding="utf-8")
            self.assertIn('"trajectories":', text)
            self.assertIn('value="trajectories"', text)
            self.assertIn('value="sim"', text)
            self.assertIn('"source":null', text)
            self.assertIn('"perturbed":', text)
            self.assertIn('"aggressive":', text)


if __name__ == "__main__":
    unittest.main()
