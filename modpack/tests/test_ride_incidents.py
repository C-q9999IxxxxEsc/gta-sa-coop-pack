from dataclasses import replace
import json
import os
import struct
from pathlib import Path
import subprocess
import tempfile
import unittest

from tools.gameplay_tests import native, ride_clip, ride_incidents, ride_physics, ride_sim, ride_trajectories
from tools.gameplay_tests.ride_snapshot import Recording


class IncidentTests(unittest.TestCase):
    def test_native_logs_import_and_replay(self):
        if not native.build.CXX.exists():
            self.skipTest("requires repository llvm-mingw")
        mod = native.ROOT / "modpack/mods/self-driving"
        exe = native.compile_cached("incident_fixture", [
            native.TESTS / "ride_incident_fixture.cpp", mod / "recorder.cpp"], [mod])
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            subprocess.run([exe], env=dict(os.environ, TEMP=temp, TMP=temp), check=True)
            logs = list((root / "SelfDriving").glob("*.ride"))
            self.assertEqual(len(logs), 5)
            full, paused, first, second, capped = sorted(logs)
            out, summary = ride_incidents.import_log(full, root)
            self.assertEqual((summary["event"], summary["trigger_frame"], summary["frames"]), ("ride", 0, 46))
            self.assertEqual(summary["recording_version"], 12)
            rec = Recording(out)
            frames = list(rec.snapshots())
            self.assertEqual((frames[0].game_ms, frames[-1].game_ms), (1000, 10000))
            self.assertTrue(all(frame.ego.motion.velocity_mps.y == 12 for frame in frames))
            self.assertEqual(frames[0].road.match.segment_index, 12)
            self.assertEqual(frames[0].ego.profile.rear_axle_y_m, -1.5)
            self.assertAlmostEqual(frames[0].ego.profile.brake_coefficient, .00364, places=6)
            self.assertAlmostEqual(frames[0].ego.profile.brake_bias, .60, places=6)
            self.assertAlmostEqual(frames[0].vehicles[0].profile.brake_bias, .5)
            self.assertTrue(frames[0].vehicles[0].player_driven)
            self.assertFalse(frames[0].ego.player_driven)
            self.assertAlmostEqual(frames[0].ego.profile.engine_acceleration, .00152, places=7)
            self.assertAlmostEqual(frames[0].ego.profile.max_braking_mps2, 36.4, places=4)
            self.assertEqual(frames[0].ego.profile.drive_type, ord("F"))
            self.assertEqual(frames[0].ego.profile.gear_count, 5)
            self.assertAlmostEqual(frames[0].ego.profile.transmission_gears[1][1], 8)
            self.assertEqual(frames[0].ego.gear, 2)
            self.assertAlmostEqual(frames[0].ego.transmission_accel_smooth, .7, places=6)
            rows = [json.loads(line) for line in (rec.directory / "decisions.jsonl").read_text().splitlines()]
            self.assertEqual([t["game_ms"] for row in rows for t in row["ticks"]], list(range(1000, 10200, 100)))
            trigger = rows[25]
            self.assertEqual(trigger["config"]["trajectory"]["wSpeed"], 4)
            self.assertEqual(trigger["config"]["trajectory"]["wStaticBuffer"], 7.25)
            self.assertEqual(trigger["reason"], "no feasible trajectory: brake (fallback withheld)")
            self.assertEqual({t["guard"] for row in rows for t in row["ticks"]}, {"none"})
            self.assertEqual(len(trigger["ticks"]), 2)
            self.assertEqual([t["game_ms"] for t in trigger["ticks"]], [6000, 6100])
            self.assertEqual(trigger["top_conflict"]["handle"], 22)
            self.assertIn("fallback withheld", rows[1]["reason"])
            self.assertEqual(trigger["candidates"][0]["conflict_prediction_error_m"], 4)
            self.assertNotIn("conflict_prediction_error_m", rows[-1]["candidates"][0])
            result = ride_sim.run_simulation(rec)
            # Imported rides simulate with the settings they were recorded with.
            self.assertEqual(result.kpis["config_overrides"]["trajectory"]["wSpeed"], 4)
            self.assertEqual(result.kpis["config_overrides"]["trajectory"]["wStaticBuffer"], 7.25)
            self.assertEqual(result.kpis["median_step_ms"], 100)
            self.assertEqual([round(s.t_sec * 1000) for s in result.steps], list(range(0, 9001, 100)))
            self.assertEqual(result.kpis["duration_sec"], 9)
            self.assertEqual(result.kpis["unrecorded_sec"], 0)
            self.check_clip(root, full, rec, frames, rows)
            out, summary = ride_incidents.import_log(paused, root)
            samples = list(ride_physics.ticks(out, summary["run_id"]))
            self.assertEqual(len(samples), 15)
            self.assertEqual((samples[0].ms, samples[-1].ms), (0, 6800))
            self.assertNotEqual(samples[9].segment, samples[10].segment)
            self.assertFalse(samples[10].inputs)
            self.assertEqual(len(samples[11].inputs), 2)
            ride_clip.cut(out, root / "pause.zip", 0, 7)
            paused_clip = ride_clip.load(root / "pause.zip", root / "pause")
            self.assertEqual(list(ride_physics.ticks(paused_clip.directory, paused_clip.run_id)), samples)
            trips = [ride_incidents.Reader(log.read_bytes(), log.stem).read()[2] for log in (first, second)]
            self.assertEqual([(w[0]["game_ms"], len(w)) for w in trips], [(30000, 5), (32000, 5)])
            out, _ = ride_incidents.import_log(second, root)
            walls = [s.objects[0].solids for s in Recording(out).snapshots()]
            self.assertEqual([[p[7:] for p in w] for w in walls], [[()] * 2] * 3 + [[(.5, .25), (-1, -1)]] * 2)
            ride_clip.cut(second, root / "wall.zip", .5, .7)
            walls = [s.objects[0].solids for s in ride_clip.load(root / "wall.zip", root / "wall").snapshots()]
            self.assertEqual([w[0][7:] for w in walls], [(.5, .25)])
            out, _ = ride_incidents.import_log(first, root)
            rows = [json.loads(line) for line in (out / "decisions.jsonl").read_text().splitlines()]
            ticks = [tick for row in rows for tick in row["ticks"]]
            self.assertEqual([t["takeover"] for t in ticks], ["none"] * 4 + ["shortcut"] * 6)
            self.assertEqual({t["steer_rad"] for t in ticks[4:]}, {.25})
            self.assertEqual({t["guard"] for t in ticks}, {"none"})
            self.assertEqual(rows[-1]["reason"], "player driving (took over with shortcut)")
            self.assertLessEqual(capped.stat().st_size, 8192)
            _, limited = ride_incidents.import_log(capped, root)
            self.assertGreater(limited["frames"], 0)
            with self.assertRaises(ValueError):
                ride_incidents.Reader(full.read_bytes()[:-10], "truncated").read()

            # Triggered clips use the same snapshot payload without a
            # trailing command block and may start well before the trigger.
            raw = full.read_bytes()
            pos = 16
            while size := struct.unpack_from("<I", raw, pos)[0]:
                pos += 8 + size
            for kind, name in enumerate(("slowdown", "stopped", "crawl"), 1):
                clip = raw[:8] + struct.pack("<II", 6000, kind) + raw[16:pos]
                event, selected, _, _, _ = ride_incidents.Reader(clip, name).read()
                self.assertEqual((event, selected["frame"]), (name, 25))

    def check_clip(self, root, full, rec, frames, rows):
        # A and B have identical layouts but different steering semantics. Without scenery so has C.
        original = frames[5:11]

        def replay(recording, window):
            return [(p.mode, p.status, p.selected, p.candidates)
                    for p in ride_trajectories.run_batch(window, recording=recording)]

        def drive(recording, window):
            return [replace(step, plan_us=0, follow_us=0) for step in ride_sim.run_simulation(recording, window).steps]

        reference = replay(rec, original)
        # import_log annotates the first command with a diagnostic after planning.
        commands = [[{k: v for k, v in t.items() if k != "reason"} for t in d["ticks"]] for d in rows[5:11]]
        for version in (10, 11, 12):
            with self.subTest(version=version):
                source = root / f"v{version}.ride"
                source.write_bytes(f"RIDELOG{version:X}".encode() + full.read_bytes()[8:])
                clip = root / f"v{version}.zip"
                ride_clip.cut(source, clip, .95, 2)
                loaded = ride_clip.load(clip, root / source.stem)
                window = list(loaded.snapshots())
                self.assertEqual(loaded.incident["recording_version"], version)
                self.assertEqual(ride_physics.steering_cut(loaded.directory), version == 10)
                self.assertEqual([s.ego for s in window], [s.ego for s in original])
                self.assertEqual(replay(loaded, window), reference)
                data = [json.loads(line) for line in (loaded.directory / "decisions.jsonl").read_text().splitlines()]
                self.assertTrue(all("candidates" not in d and "predictions" not in d for d in data))
                self.assertEqual([d["ticks"] for d in data], commands)
                self.assertEqual(drive(loaded, window), drive(rec, original))
        with self.assertRaisesRegex(ValueError, "no snapshots"):
            ride_clip.cut(full, root / "empty.zip", 11, 12)

    def test_farther_progress_loses_on_comfort(self):
        def candidate(distance, progress, comfort):
            return dict(rejected=[], violations=0, label="example", distance_m=distance,
                        cost_progress=progress, cost_comfort=comfort, cost_total=progress+comfort)

        d = dict(ticks=[dict(override_accepted=True, guard="none", expired=False, brake=.5)],
                 candidates=[candidate(3, -1, 0), candidate(10, -2, 1.5)],
                 status="feasible", selected=0, predictions=[])
        ride_incidents.explain(d, {}, 0)
        self.assertIn("follower braking", d["reason"])
        alt = d["farther_alternative"]
        self.assertEqual((alt["index"], alt["extra_travel_m"], alt["extra_cost"]), (1, 7, .5))
        self.assertEqual(alt["cost_deltas"], {"progress": -1, "comfort": 1.5})
        # Older recordings may contain stops by the retired wall guard.
        d["ticks"][0]["guard"] = "hard_stop"
        ride_incidents.explain(d, {}, 0)
        self.assertEqual(d["reason"], "wall sensor hard_stop")
