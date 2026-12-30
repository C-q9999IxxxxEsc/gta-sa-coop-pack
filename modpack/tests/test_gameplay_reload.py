import hashlib
import json
from argparse import Namespace
from contextlib import contextmanager
from pathlib import Path
import tempfile
import unittest
from unittest import mock

from tools import modpack  # Set up the tools import path used by the command-line runner.
from tools import test as runner
from tools.gameplay_tests import host, warm
from tools.gameplay_tests.registry import discover
from tools.gameplay_tests.reload import confirm


class GameplayReloadTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.shadow = self.root / ".shadow/pid_234_1/FairPolice.0002.dll"
        self.shadow.parent.mkdir(parents=True)
        self.shadow.write_bytes(b"edited")
        self.success = "[10:12:34.123] [PID 234] [Host] RELOADED FairPolice (#2)\n"

    def confirm(self, log):
        return confirm(self.root, log, 234, "FairPolice", 2, hashlib.sha256(b"edited").hexdigest())

    def test_driver_instrumentation_is_not_a_release_input(self):
        from tools import build
        player = build.targets()['self_driving']
        dev = build.targets(dev_host=True)['self_driving']
        probe = build.targets([str(build.ROOT / 'tools/gameplay_tests/probe/example.cpp')])['self_driving']
        self.assertEqual(player['out'], 'SelfDriving.asi')
        self.assertFalse(any('SELFDRIVING_' in flag for flag in player['defines']))
        self.assertEqual(dev['out'], 'dev/SelfDriving.asi')
        self.assertIn('-DSELFDRIVING_LOADER', dev['defines'])
        self.assertNotIn('-DSELFDRIVING_INPUT_FILTER', dev['defines'])
        self.assertEqual(probe['out'], 'probe/SelfDriving.asi')
        self.assertIn('-DSELFDRIVING_INPUT_FILTER', probe['defines'])
        self.assertEqual(host.plugin_binary('SelfDriving'), host.BIN / probe['out'])
        self.assertEqual(host.plugin_binary('AskForRide'), host.BIN / 'AskForRide.asi')

    def test_exact_shadow_and_generation_required(self):
        self.assertEqual(self.confirm(self.success), self.shadow.name)
        self.assertIsNone(self.confirm(self.success.replace("PID 234", "PID 235")))
        self.assertIsNone(self.confirm(self.success.replace("FairPolice", "Other")))
        for log in (self.success.replace("#2", "#1"), self.success + self.success.replace("#2", "#3")):
            with self.assertRaisesRegex(ValueError, "generation"):
                self.confirm(log)
        self.shadow.write_bytes(b"old")
        with self.assertRaisesRegex(ValueError, "hash"):
            self.confirm(self.success)

    def test_failed_reload_never_accepts_old_shadow(self):
        with self.assertRaisesRegex(ValueError, "COPY FAILED"):
            self.confirm("[PID 234] [Host] COPY FAILED FairPolice (err 5)")
        with self.assertRaisesRegex(ValueError, "INIT FAILED"):
            self.confirm(self.success + "[PID 234] [Host] INIT FAILED: FairPolice")
        self.shadow.with_name("FairPolice.0001.dll").write_bytes(b"old")
        with self.assertRaisesRegex(ValueError, "one loaded shadow"):
            self.confirm(self.success)

    def test_only_new_evidence_survives_reuse(self):
        artifacts = self.root / "artifacts"
        artifacts.mkdir()
        log = self.root / "scripts/FairPolice.log"
        log.parent.mkdir()
        log.write_text("previous dispatch\n")
        for name in ("result.json", "failure.bmp", "timeline.jsonl", "dispatch.fpf", "snapshot.fpf"):
            (self.root / name).write_bytes(b"stale")
        suite = discover()["fair-police/bike-response"]
        with host.evidence(self.root, artifacts, suite.plugin, reused=True, outputs=suite.outputs):
            with log.open("a") as out:
                out.write("current dispatch\n")
            (self.root / "timeline.jsonl").write_text("current")
        self.assertEqual((artifacts / log.name).read_text(), "current dispatch\n")
        self.assertEqual((artifacts / "timeline.jsonl").read_text(), "current")
        self.assertFalse((artifacts / "failure.bmp").exists())
        self.assertFalse((artifacts / "result.json").exists())
        self.assertFalse((artifacts / "dispatch.fpf").exists())
        self.assertFalse((artifacts / "snapshot.fpf").exists())

    def test_reuse_requires_verified_reset_from_same_game(self):
        state = dict(key="compatible", game=str(self.root), name="owner")
        (self.root / "warm.txt").write_text("owner")
        (self.root / "ready.json").write_text(json.dumps(dict(pid=234)))
        (self.root / "result.json").write_text(json.dumps(dict(run_id="first")))
        summary = self.root / "build/test-runs/first/summary.json"
        with mock.patch.object(warm, "ROOT", self.root), mock.patch.object(host, "pids", return_value=[234]):
            self.assertFalse(warm.reusable(state, None, "compatible"))
            for pid, clean in ((235, True), (234, False), (234, True)):
                modpack.write_json(summary, dict(run_id="first", game_pid=pid, clean=clean))
                self.assertEqual(warm.reusable(state, None, "compatible"), pid == 234 and clean)
                self.assertFalse(warm.reusable(state, None, "changed"))

    def test_mod_edits_are_warm_but_changed_probe_or_host_requires_restart(self):
        files = ("gta_sa.exe", "vorbisFile.dll", "Play-Modpack.cmd", "coop.dll", "coop-server.exe",
                 "DevHotReload.asi", "save")
        for name in files:
            (self.root / name).write_bytes(b"original")
        with mock.patch.object(host, "BIN", self.root):
            def key():
                return warm.identity(self.root, self.root / "save", "FairPolice")

            initial = key()
            (self.root / "FairPolice.asi").write_bytes(b"recompiled")
            self.assertEqual(initial, key())
            # The ride reloads independently, but its statically loaded host
            # cannot be replaced without a fresh game process.
            def ride_key():
                return warm.identity(self.root, self.root / "save", "AskForRide", ["PedRobbery"])

            (self.root / "PedRobbery.asi").write_bytes(b"original")
            ride = ride_key()
            (self.root / "AskForRide.asi").write_bytes(b"recompiled")
            self.assertEqual(ride, ride_key())
            (self.root / "PedRobbery.asi").write_bytes(b"updated")
            self.assertNotEqual(ride, ride_key())
            for name in files:
                (self.root / name).write_bytes(b"updated")
                self.assertNotEqual(initial, key(), name)
                (self.root / name).write_bytes(b"original")

    @mock.patch("builtins.print")
    def test_default_save_is_generated_once_per_main_scm(self, _print):
        scm = self.root / "data/script/main.scm"
        scm.parent.mkdir(parents=True)
        scm.write_bytes(b"story")
        body = b"BLOCK" + b"clean"
        data = body + sum(body).to_bytes(4, "little")
        games = []

        @contextmanager
        def sandbox(_instance, save, **_):
            self.assertIsNone(save)  # a new game, never a personal save
            game = self.root / f"game{len(games)}"
            game.mkdir()
            games.append(game)
            yield game

        def wait(game, *_, **__):
            self.assertTrue((game / "clean-save.txt").exists())
            (game / "clean.b").write_bytes(data)

        with mock.patch.object(host, "CLEAN", self.root / "saves"), mock.patch.object(host, "build"), \
                mock.patch.object(host, "sandbox", sandbox), mock.patch.object(host, "process"), \
                mock.patch.object(host, "wait", wait):
            first = host.clean_save(self.root)
            self.assertEqual(first.read_bytes(), data)
            self.assertEqual(host.clean_save(self.root), first)
            self.assertEqual(len(games), 1)
            first.write_bytes(b"truncated")
            self.assertEqual(host.clean_save(self.root).read_bytes(), data)
            scm.write_bytes(b"another story")
            self.assertNotEqual(host.clean_save(self.root), first)
            self.assertEqual(len(games), 3)

    @mock.patch("builtins.print")
    def test_benchmark_tolerates_one_clean_failure_but_requires_five_completed_runs(self, _print):
        args = Namespace(scenario=runner.DOWNTOWN, timeout=190, repeat=5)
        success = dict(run_id="ride", verdict="PASS", travel_ms=80000, clean=True)
        failure = dict(run_id="ride", verdict="FAIL", travel_ms=16000, clean=True)
        with mock.patch.object(runner, "atomic") as write, mock.patch.object(runner, "run_case") as run:
            run.side_effect = [failure] + [success] * 4
            self.assertEqual(runner.benchmark(args, None), 0)
            self.assertEqual(json.loads(write.call_args.args[1])["arrivals"], 4)
            run.side_effect = [failure] * 2 + [success] * 3
            self.assertNotEqual(runner.benchmark(args, None), 0)
            run.side_effect = [success] * 4 + [dict(run_id="ride", verdict="TIMEOUT")]
            self.assertNotEqual(runner.benchmark(args, None), 0)
            run.side_effect = [success]
            with mock.patch.object(runner.time, "monotonic", side_effect=[0, 721, 721]):
                self.assertNotEqual(runner.benchmark(args, None), 0)
            self.assertEqual(json.loads(write.call_args.args[1])["attempts"], 1)
            args.scenario = runner.JUNCTION
            run.side_effect = [success]
            with mock.patch.object(runner.time, "monotonic", side_effect=[0, 301, 301]):
                self.assertNotEqual(runner.benchmark(args, None), 0)
            self.assertEqual(args.timeout, 95)
            self.assertEqual(json.loads(write.call_args.args[1])["attempts"], 1)
