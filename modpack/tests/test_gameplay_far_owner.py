"""Synthetic two-client timelines for ambient/far-owner. Handles and animation clocks differ between the clients."""
from argparse import Namespace
from contextlib import contextmanager, nullcontext
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from tools import test
from tools.gameplay_tests import far_owner, host, pair, registry

ACTOR, COPY, HANDED = (31 << 8) | 5, (12 << 8) | 9, (44 << 8) | 2
FIRST, SECOND = 0x2007, 0x1003  # the ID's high digit is its creator's player number plus one
LAP = 12.17


class FarOwnerTests(unittest.TestCase):
    def setUp(self):
        self.build()

    def build(self, observer="host"):
        """Observer = host (player 0) and owner = guest (player 1), or the other way round."""
        me, them = (0, 1) if observer == "host" else (1, 0)
        self.owner_id, self.observer_id = them, me
        first, second = (FIRST, SECOND) if observer == "host" else (SECOND, FIRST)
        self.first, self.second = first, second
        self.report = dict(scenario="ambient/far-owner", clients=dict(
            owner=dict(local=them, side="guest" if observer == "host" else "host"),
            observer=dict(local=me, side=observer)))
        self.results = {role: dict(verdict="PASS", step="finish", actual="ok") for role in ("owner", "observer")}
        self.rows = {"owner": [], "observer": []}
        self.now = 500_000
        self.log = [f"[10:00:00.000] INF far-owner clock {self.now}"]
        self.switch(True, -5000)
        self.switch(False, 0)
        nobody = dict(handle=-1, live=0, target="none")
        for step, (metres, _) in far_owner.BAND.items():
            self.now += 2000  # teleport
            if step == "in-50":
                self.switch(True)
            if step == "out-100":
                self.switch(False)
            self.both("band", step, metres, 24, nobody, nobody)
        # The observer is back at 1000 m. The action's time is the game clock minus its start.
        self.began = self.now
        own = dict(target="own", handle=ACTOR, owner=them, net_id=0)
        self.both("act-alone", "wait-action", 1000, 8, own, nobody, owner_event="action running")
        own.update(net_id=first)
        copy = dict(target="mirror", handle=COPY, owner=them, net_id=first, asked_net=first)
        self.both("shared", "shared", 100, 12, own, copy, owner_event="announcement", observer_event="mirror found")
        self.both("shared", "adopt", 30, 1, own, copy, owner_event="transfer requested", observer_event="transfer offered")
        gone = dict(target="own", handle=ACTOR, live=0, owner=-1, net_id=0, clip=0)
        copy.update(owner=me, net_id=0, clip=0)
        self.both("give-away", "adopt", 140, 1, gone, copy)
        copy.update(net_id=second)
        handed = dict(target="handed", handle=HANDED, owner=me, net_id=second, asked_net=second, clip=0)
        self.both("aftermath", "aftermath", 140, 12, handed, copy, owner_event="handed copy", observer_event="adopted",
                  walk=.3)

    def switch(self, off, offset=None):
        at = self.now - 500_000 + (offset or 0)
        s, ms = divmod(36_000_000 + at, 1000)
        text = "handed over (player 0's)" if off else "local (player 1's)"
        self.log.append(f"[{s // 3600:02d}:{s // 60 % 60:02d}:{s % 60:02d}.{ms:03d}] INF Population generation {text}")

    def both(self, owner_step, observer_step, metres, count, owner, observer, owner_event="sample",
             observer_event="sample", walk=0):
        for i in range(count):
            self.now += 250
            for role, step, actor, event, clock in (("owner", owner_step, owner, owner_event, 3.0),
                                                    ("observer", observer_step, observer, observer_event, 71.0)):
                seconds = (self.now - getattr(self, "began", self.now)) / 1000
                row = dict(step=step, event=event if not i else "sample", elapsed_ms=self.now - 499_000, now_ms=self.now,
                           players_m=metres, mission=0, scene=0, on_mission=0, host_mission=0, ped_density=1,
                           own=9, own_announced=0 if metres == 1000 else 4, theirs=0 if metres == 1000 else 6,
                           asked_net=0, live=1, owner=-1, net_id=0, model=7, pos=[1031 + walk * i, -1564, 13], age_ms=40,
                           clip=1, clip_fading=0, clip_instance=1, clip_total=LAP, clip_time=seconds % LAP,
                           sync_time=(seconds - .04) % LAP, anim_clock=clock + seconds)
                self.rows[role].append(row | actor)

    def compare(self):
        far_owner.compare(self.report, self.results, self.rows, self.log)
        return self.report["verdict"], self.report["step"]

    def find(self, role, event):
        rows = self.rows[role]
        return next(i for i, r in enumerate(rows) if r["event"] == event)

    def test_announcement_and_transfer_keep_one_civilian_in_both_directions(self):
        for observer in ("host", "guest"):
            with self.subTest(observer=observer):
                self.build(observer)
                self.assertEqual(self.compare(), ("PASS", "authority"))
                self.assertEqual((self.report["announced_id"], self.report["new_id"]), (self.first, self.second))
                self.assertGreater(self.report["after_transfer"]["walked_m"], 1.5)
                table = self.report["population"]
                self.assertFalse(table["out-75"]["guest_makes_people"])
                self.assertTrue(table["in-75"]["guest_makes_people"])

    def test_missing_actor(self):
        for role, event in (("owner", "action running"), ("observer", "mirror found")):
            with self.subTest(role=role):
                self.build()
                for row in self.rows[role][self.find(role, event) + 4:]:
                    row.update(live=0, clip=0, owner=-1, net_id=0)
                self.assertEqual(self.compare(), ("FAIL", "actor-missing"))

    def test_clip_restart(self):
        for role, event in (("owner", "announcement"), ("observer", "mirror found")):
            with self.subTest(role=role):
                self.build()
                at = self.find(role, event) + 4
                for i, row in enumerate(self.rows[role][at:at + 5]):
                    row["clip_time"] = i * .25
                self.assertEqual(self.compare(), ("FAIL", "clip-restarted"))
        # The same position in a new clip instance is a restart too, and a copy that starts from zero never joined.
        self.build()
        for row in self.rows["owner"][self.find("owner", "announcement") + 4:]:
            row["clip_instance"] = 2
        self.assertEqual(self.compare(), ("FAIL", "clip-restarted"))
        self.build()
        for row in self.rows["observer"][self.find("observer", "mirror found"):]:
            row["clip_time"] = (row["clip_time"] + 5) % LAP
        self.assertEqual(self.compare(), ("FAIL", "clip-restarted"))

    def test_laps_of_the_clip_are_not_restarts(self):
        rows = [dict(clip=1, clip_fading=0, clip_instance=1, clip_total=LAP, clip_time=t % LAP, anim_clock=50 + t,
                     elapsed_ms=0, event="sample") for t in (11.7, 12, 12.3, 24.2, 24.6)]
        far_owner.continuous_clip(rows)

    def test_different_actor_in_the_same_slot(self):
        for role, event, handle in (("owner", "announcement", ACTOR), ("observer", "mirror found", COPY)):
            with self.subTest(role=role):
                self.build()
                for row in self.rows[role][self.find(role, event) + 4:]:
                    if row["handle"] == handle:
                        row["handle"] += 1  # next generation, same slot, ID and clip
                self.assertEqual(self.compare(), ("FAIL", "actor-slot-reused"))
        # The announcement itself must not hide it.
        self.build()
        for row in self.rows["owner"][self.find("owner", "announcement"):]:
            if row["handle"] == ACTOR:
                row["handle"] += 1
        self.assertEqual(self.compare(), ("FAIL", "actor-slot-reused"))

    def test_other_identity_changes(self):
        def shared(role, event, **change):
            for row in self.rows[role][self.find(role, event) + 4:]:
                if row["live"]:
                    row.update(change)

        for want, role, event, fields in (
            ("actor-replaced", "observer", "mirror found", dict(handle=COPY + 256)),
            ("actor-new-owner", "observer", "mirror found", dict(owner=0)),
            ("actor-renumbered", "owner", "announcement", dict(net_id=FIRST + 1)),
            ("actor-withdrawn", "owner", "announcement", dict(net_id=0)),
        ):
            with self.subTest(want=want):
                self.build()
                shared(role, event, **fields)
                self.assertEqual(self.compare(), ("FAIL", want))
        self.build()
        for row in self.rows["owner"][self.find("owner", "action running"):self.find("owner", "announcement")]:
            row["net_id"] = FIRST
        self.assertEqual(self.compare(), ("FAIL", "far-identity"))
        self.build()
        self.rows["observer"][self.find("observer", "adopted")]["net_id"] = FIRST
        self.assertEqual(self.compare()[0], "FAIL")

    def test_population_contradictions(self):
        def far(**change):
            for row in self.rows["owner"]:
                if row["now_ms"] <= 502_000 + 24 * 250:
                    row.update(change)

        far(own=0)
        self.assertEqual(self.compare(), ("FAIL", "far-population"))
        self.build()
        far(theirs=2)
        self.assertEqual(self.compare(), ("FAIL", "far-isolation"))
        self.build()
        self.log.pop()  # never switched back on at 100 m
        self.assertEqual(self.compare(), ("FAIL", "generation-out-100"))
        self.build()
        self.log = self.log[:-2]  # never handed over at 50 m
        self.assertEqual(self.compare(), ("FAIL", "generation-in-50"))

    def test_runs_that_cannot_answer_are_not_verdicts(self):
        for field, value, message in (("host_mission", 1, "host_mission active"), ("scene", 1, "scene active"),
                                      ("ped_density", 0, "density"), ("players_m", 300, "players not")):
            with self.subTest(field=field):
                self.build()
                self.rows["owner"][20][field] = value
                with self.assertRaisesRegex(ValueError, message):
                    self.compare()
        self.build()
        self.rows["observer"][self.find("observer", "mirror found")]["asked_net"] = 0
        with self.assertRaisesRegex(ValueError, "without an ID"):
            self.compare()
        self.build()
        self.log.pop(0)
        with self.assertRaisesRegex(ValueError, "clock marker"):
            self.compare()

    def test_kept_pose_is_reported_and_probe_failure_is_not_hidden(self):
        for row in self.rows["observer"][self.find("observer", "adopted"):]:
            row["clip"] = 1
        self.compare()
        self.assertIn("pose KEPT", self.report["actual"])
        self.build()
        self.rows["observer"] = self.rows["observer"][:self.find("observer", "adopted")]
        self.results["observer"] = dict(verdict="FAIL", step="new-id", actual="condition not reached before deadline")
        self.assertEqual(self.compare(), ("FAIL", "new-id"))
        self.results["observer"] = dict(verdict="PASS")
        with self.assertRaisesRegex(ValueError, "evidence is missing"):
            self.compare()

    def test_runner_accepts_a_pair_without_a_plugin(self):
        suite = registry.discover()["ambient/far-owner"]
        self.assertIsNone(suite.plugin)
        run = self.report["run_id"] = "2" * 32
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder)
            for role, client in self.report["clients"].items():
                (path / role).mkdir()
                client["pid"] = 100 + client["local"]
                other = 1 - client["local"]
                base = dict(run_id=run, scenario="ambient/far-owner", world=3, role=role, local=client["local"], peer=other)
                trace = [r | base for r in self.rows[role]]
                last = trace[-1]
                trace += [last | dict(step="finish", event="enter"), last | dict(step="finish", event="all conditions satisfied"),
                          base | dict(step="reset", event="removed", elapsed_ms=last["elapsed_ms"])]
                (path / role / "timeline.jsonl").write_text("\n".join(map(json.dumps, trace)))
                (path / role / "result.json").write_text(json.dumps(base | dict(
                    pid=client["pid"], verdict="PASS", step="finish", actual="ok", elapsed_ms=9, scenario_ms=5, reset_ms=1)))
            (path / "owner/coop.log").write_text("\ufeff" + "\n".join(self.log), encoding="utf-8")
            pair.verify(path, self.report, suite)
        self.assertEqual(self.report["verdict"], "PASS")

    def test_launch_deploys_only_the_client_and_relays_barriers(self):
        """The whole paired command with fake games: no build, process or socket."""
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            binaries = root / "bin"
            binaries.mkdir()
            for name in ("coop.dll", "coop-server.exe", "gta_sa.exe", "vorbisFile.dll", "save.b"):
                (binaries / name).write_text(name)
            games, targets = {}, []

            @contextmanager
            def sandbox(instance, save, *, session, guest):
                game = root / ("guest" if guest else "host")
                (game / "scripts").mkdir(parents=True)
                (game / "coop").mkdir()
                (game / "coop.asi").write_text("coop.dll")
                yield game

            def wait(game, job, deadline, output, *, guest):
                games[guest] = game
                (game / "ready.json").write_text(json.dumps(dict(pid=5 + guest, host=int(not guest), local=int(guest))))
                (game / "result.json").write_text("{}")
                if guest:
                    (game / "acting.out").write_text("run 7 0")

            def verify(artifacts, report, suite):
                self.assertEqual({r: c["side"] for r, c in report["clients"].items()}, dict(observer="host", owner="guest"))
                self.assertFalse(list(games[True].glob("scripts/*")))
                self.assertEqual((games[False] / "acting.in").read_text(), "run 7 0")
                report.update(verdict="PASS", actual="ok")

            args = Namespace(scenario="ambient/far-owner", observer=None, seed=None, direction=None, network=None,
                             instance=None, save=None, asi=None, timeout=5)
            with patch.multiple(host, inputs=lambda *a: (binaries, binaries / "save.b"), sandbox=sandbox, wait=wait,
                                BIN=binaries, evidence=lambda *a, **k: nullcontext(), process=lambda game: nullcontext(game),
                                pids=lambda job: [5, 6], build=lambda artifacts, wanted: targets.append(wanted)), \
                    patch.object(pair, "verify", verify), patch.object(test, "ROOT", root), \
                    patch.object(test.warm, "LAST", root / "last.json"), patch("builtins.print"):
                status = test.paired_case(args, registry.discover()[args.scenario])
            summary = json.loads(next(root.glob("build/test-runs/*/summary.json")).read_text())
        self.assertEqual((status, summary["actual"], targets, summary["sha256"]["plugin"]), (0, "ok", [[]], None))


if __name__ == "__main__":
    unittest.main()
