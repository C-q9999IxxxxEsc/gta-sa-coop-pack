import json
from dataclasses import replace
import math
import subprocess
import tempfile
import unittest
from pathlib import Path

from tools.gameplay_tests import ride_trajectories as rt
from tools.gameplay_tests import ride_incidents, ride_sim
from tools.gameplay_tests.ride_model import Model, Vec3, WorldObject
from tools.gameplay_tests.ride_paths import generator
from tools.gameplay_tests.ride_planner import CONFIG_FIELDS, RETIRED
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

    def test_sim_config_overrides_are_validated(self):
        merged = ride_sim.merge_config_overrides(
            {"trajectory": {"hardPedMarginM": -1.5, "desiredSpeedMps": 31.3}},
            {"trajectory": {"desiredSpeedMps": 24.0}, "follow": {"speedKp": 3.2}},
        )
        self.assertEqual(merged["trajectory"]["hardPedMarginM"], -1.5)
        self.assertEqual(merged["trajectory"]["desiredSpeedMps"], 24.0)
        with self.assertRaises(ValueError):
            ride_sim.merge_config_overrides({}, {"trajectory": {"notASetting": 1.0}})
        with self.assertRaises(ValueError):
            ride_sim.merge_config_overrides({}, {"prediction": {"includePedestrians": 1.}})
        with self.assertRaises(ValueError):
            ride_sim.merge_config_overrides({}, {"trajectory": {"hardPeople": 1}})
        with self.assertRaises(ValueError):
            ride_sim.merge_config_overrides({}, {"path": {"clearanceM": True}})
        with self.assertRaises(ValueError):
            ride_sim.merge_config_overrides({}, {"trajectory": {"dynamicContactPenalty": math.inf}})

    def test_recorded_settings_can_be_replayed(self):
        for section, keys in ride_incidents.CONFIG.items():
            for key in keys.split():
                self.assertTrue(key in CONFIG_FIELDS[section] or key in RETIRED)
        self.assertIs(CONFIG_FIELDS["trajectory"]["hardPeople"], bool)

    def test_replay_supervisor_and_coverage_match_sim(self):
        from tools import build
        if not build.CXX.exists():
            self.skipTest("requires repository llvm-mingw")
        rec = Recording(self.folder)
        snap = next(rec.snapshots())
        ego = replace(snap.ego, gas=0., motion=replace(snap.ego.motion, velocity_mps=Vec3(0, 0, 0)))
        # A wall two centimetres beyond the front bumper, with room to reverse.
        wall = WorldObject(Model(1, "wall", None), ego.motion.pose, 1, True, None,
                           ((0., 2.73, 0., 5., .1, 2., 0.),))
        blocked = replace(snap, vehicles=(), ego=ego, objects=(wall,))
        incomplete = replace(blocked, coverage=replace(blocked.coverage, objects_at_capacity=True))
        overrides = {"path": {"steerRateRadS": 3.2, "clearanceM": .2},
                     "trajectory": {"hardParkedVehicles": True, "hardPeople": True, "dynamicContactPenalty": 9.}}
        for first, mode in ((blocked, "MANOEUVRE"), (incomplete, "CRAWL")):
            with self.subTest(mode=mode):
                snaps = [first, replace(first, frame=1, elapsed_ms=80, game_ms=1080)]
                plan = rt.run_batch(snaps, config_overrides=overrides)[0]
                step = ride_sim.run_simulation(rec, snaps, max_sim_sec=.08, config_overrides=overrides).steps[0]
                self.assertEqual(plan.mode, mode)
                self.assertEqual(plan.status, step.plan_status)
                if mode == "MANOEUVRE":  # brakes while it searches
                    self.assertEqual(plan.selected, -1)
                    continue
                self.assertGreaterEqual(plan.selected, 0)
                selected = plan.candidates[plan.selected]
                self.assertEqual(selected.profile, step.selected_profile)
                self.assertNotIn("reverse_escape", selected.label)

        # The intervening wall triggers a manoeuvre, which is driven to its end.
        moving = replace(ego, motion=replace(ego.motion, velocity_mps=Vec3(0, 1, 0)))
        clear = replace(blocked, ego=moving, objects=())
        snaps = [replace(s, frame=i, game_ms=1000 + 80*i, elapsed_ms=80*i)
                 for i, s in enumerate((clear, blocked, clear, clear))]
        self.assertEqual([p.mode for p in rt.run_batch(snaps)], ["CRUISE"] + ["MANOEUVRE"] * 3)
        self.assertEqual([p.mode for p in rt.run_batch(snaps, stride=2)], ["CRUISE", "MANOEUVRE"])
        # A new route to the same place does not interrupt it.
        snaps[2] = replace(snaps[2], road=replace(clear.road, revision=2))
        self.assertEqual(rt.run_batch(snaps)[2].mode, "MANOEUVRE")

    def test_normal_pace_reaches_waypoint_sooner_and_stops(self):
        rec = Recording(self.folder)
        clear = [replace(s, vehicles=()) for s in rec.snapshots()]
        previous = ride_sim.run_simulation(rec, clear, max_sim_sec=13.,
            config_overrides={"trajectory": {"desiredSpeedMps": 18.}})
        normal = ride_sim.run_simulation(rec, clear, max_sim_sec=13.)
        self.assertTrue(previous.arrived and normal.arrived)
        self.assertLess(normal.kpis["arrival_sec"], previous.kpis["arrival_sec"] * .9)
        self.assertGreater(normal.kpis["max_speed_mps"], 23.)
        self.assertLess(abs(normal.steps[-1].speed_mps), .25)
        self.assertTrue(normal.kpis["collision_free"])
        self.assertEqual(normal.kpis["out_of_lane_sec"], 0.)

    def test_pace_change_and_speed_override(self):
        from tools import build
        if not build.CXX.exists():
            self.skipTest("requires repository llvm-mingw")
        rec = Recording(self.folder)
        snaps = [replace(s, vehicles=()) for s in rec.snapshots()]
        slow = {"trajectory": {"desiredSpeedMps": 4.}}
        fast = {"trajectory": {"desiredSpeedMps": 24.}}
        rec.incident = dict(config=slow, trigger_frame=0, arrival_m=18, replan_ms=75)
        self.write("decisions.jsonl", [dict(run_id=rec.run_id, frame=s.frame, hurry=s.frame >= 3,
                                            config=slow if s.frame < 3 else fast) for s in snaps])
        plans = rt.run_batch(snaps, recording=rec)
        self.assertLess(max(c.target_speed for c in plans[2].candidates),
                        max(c.target_speed for c in plans[3].candidates))
        forced = rt.run_batch(snaps, recording=rec, config_overrides=slow)
        self.assertLess(max(c.target_speed for c in forced[3].candidates),
                        max(c.target_speed for c in plans[3].candidates))
        replay = ride_sim.run_simulation(rec, snaps)
        self.assertEqual(replay.kpis["config_changes"], [dict(frame=3, hurry=True, config=fast)])
        self.assertEqual(ride_sim.run_simulation(rec, snaps[4:]).kpis["config_overrides"], fast)
        fixed = ride_sim.run_simulation(rec, snaps, config_overrides=slow)
        self.assertGreater(replay.steps[-1].speed_mps, fixed.steps[-1].speed_mps)

    def test_sim_rejects_truncated_headers_and_unordered_timelines(self):
        from tools import build
        if not build.CXX.exists():
            self.skipTest('requires repository llvm-mingw')
        rec = Recording(self.folder)
        snaps = list(rec.snapshots())[:3]
        route = rec.routes[1]
        exe = ride_sim.rides()
        for packet, expected in (
            (b'\x08\x00', b'short packet header'),
            (ride_sim.encode_sim_packet(rec, [snaps[1], snaps[0], snaps[2]], route), b'invalid observation timeline'),
            (ride_sim.encode_sim_packet(rec, snaps, route, schedule=[(0, False, {}), (0, True, {})]),
             b'out-of-order planner settings'),
        ):
            with self.subTest(expected=expected):
                result = subprocess.run([exe, 'simulate'], input=packet, capture_output=True, timeout=10)
                self.assertEqual(result.returncode, 1)
                self.assertIn(expected, result.stderr)
                self.assertFalse(result.stdout)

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
        self.assertAlmostEqual(raw.steps[0].z, snaps[0].ego.motion.pose.position.z, places=4)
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

        # An override must change the driving, not just the report.
        slow = ride_sim.run_simulation(rec, snaps, max_sim_sec=1., config_overrides={"trajectory": {"desiredSpeedMps": 4.0}})
        self.assertLess(slow.steps[-1].speed_mps, reactive.steps[-1].speed_mps - 1)

    def test_recorded_ticks_route_loss_and_new_target(self):
        from tools import build
        if not build.CXX.exists():
            self.skipTest("requires repository llvm-mingw")
        rec = Recording(self.folder)
        rec.incident = dict(config={}, trigger_frame=0, arrival_m=18, replan_ms=75)
        snaps = [replace(s, vehicles=()) for s in list(rec.snapshots())[:3]]
        self.write("decisions.jsonl", [
            dict(run_id=rec.run_id, frame=i, config={}, hurry=False, ticks=[dict(game_ms=1000+t) for t in times])
            for i, times in enumerate(((0, 17, 33), (50, 66, 83), (100,)))])
        first = rec.routes[1]
        high = tuple(replace(n, position=Vec3(n.position.x, n.position.y, 8)) for n in first.nodes)
        rec.routes[2] = replace(first, version=2, revision=2, nodes=high, target_xy=(100, 120))
        for i in (1, 2):
            snaps[i] = replace(snaps[i], road=replace(snaps[i].road, route_version=2, revision=2, waypoints=high))
        result = ride_sim.run_simulation(rec, snaps)
        self.assertEqual([round(s.t_sec*1000) for s in result.steps], [0, 17, 33, 50, 66, 83, 100])
        self.assertEqual([s.route_index for s in result.steps], [0]*3 + [1]*4)
        self.assertEqual(result.kpis["route_changes"], [1])
        self.assertEqual(result.kpis["route_unmatched_sec"], .05)
        self.assertEqual(result.steps[-1].z, 0)
        self.assertGreater(result.final_dist_goal_m, 150)
        self.assertEqual([round(s.t_sec*1000) for s in ride_sim.run_simulation(rec, snaps[1:]).steps],
                         [0, 16, 33, 50])
        fixed = ride_sim.run_simulation(rec, snaps, sim_dt_sec=.04)
        self.assertEqual([round(s.t_sec*1000) for s in fixed.steps], [0, 40, 80])

        # Missing GPS removes guidance without inventing a new route lock.
        snaps[1] = replace(snaps[1], road=replace(snaps[0].road, match=None, waypoints=()))
        snaps[2] = replace(snaps[2], road=snaps[0].road)
        gap = ride_sim.run_simulation(rec, snaps)
        self.assertEqual(gap.kpis["route_changes"], [])
        self.assertEqual([s.road_matched for s in gap.steps], [True]*3 + [False]*3 + [True])

    def test_static_step_height(self):
        from tools import build
        if not build.CXX.exists():
            self.skipTest("requires repository llvm-mingw")
        rec = Recording(self.folder)
        snaps = list(rec.snapshots())[:2]
        for height in (.4, .5):
            wall = WorldObject(Model(1, "wall", None), snaps[0].ego.motion.pose, 1, True, None,
                               ((0, 0, -.99 + height/2, 55, .1, height/2, 0),))
            snaps[0] = replace(snaps[0], objects=(wall,))
            result = ride_sim.run_simulation(rec, snaps, max_sim_sec=.05)
            self.assertEqual(bool(result.steps[0].collision_flags & 1), height > .45)

    def test_native_trajectory_planning_and_viewer_overlay(self):
        from tools import build
        if not build.CXX.exists():
            self.skipTest("requires repository llvm-mingw")
        snaps = list(Recording(self.folder).snapshots())
        plans = rt.run_batch(snaps, pred_model="cv_raw", desired_speed_mps=12.5)
        self.assertEqual(len(plans), 15)

        # Frame 0: crossing car #99 blocks center cruise around t=2.0s, but feasible yield/bypass exists
        fp0 = plans[0]
        self.assertEqual(fp0.status, 0)  # FeasibleOptimal
        self.assertGreaterEqual(fp0.selected, 0)
        self.assertEqual(fp0.candidates[fp0.selected].violations, 0)
        conflicting = [c for c in fp0.candidates if c.conflict_handle == 99]
        self.assertTrue(conflicting)
        self.assertGreater(fp0.candidates[fp0.selected].min_dynamic_gap, 0)

        # With hardPeople, the same conflicting trajectories must be rejected
        # when the crossing vehicle is driven by another player.
        first = snaps[0]
        player = replace(first, vehicles=(replace(first.vehicles[0], player_driven=True),))
        def dynamic_rejections(snapshot):
            plan = rt.run_batch([snapshot], pred_model="cv_raw", desired_speed_mps=12.5,
                                config_overrides={"trajectory": {"hardPeople": True}})[0]
            return [c for c in plan.candidates if c.violations & 4]
        self.assertFalse(dynamic_rejections(first))
        self.assertTrue(dynamic_rejections(player))

        # Verify unified HTML viewer embeds trajectories cleanly
        with generator() as gen:
            html = viewer(self.folder, self.summary, generate=gen)
            text = html.read_text(encoding="utf-8")
            self.assertIn('"trajectories":', text)


if __name__ == "__main__":
    unittest.main()
