from contextlib import nullcontext
import json
import os
from pathlib import Path
import random
import shutil
import socket
import struct
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from tools.gameplay_tests import fair_police, network, pair, registry


class PairedEvidenceTests(unittest.TestCase):
    """Local handles, clock origins and mirror tasks deliberately disagree."""

    def setUp(self):
        self.report = dict(scenario="fair-police/bike-response",
                           clients=dict(observer=dict(local=1), owner=dict(local=0)))
        self.results = dict(observer=dict(verdict="PASS", assignments=0), owner=dict(verdict="PASS", assignments=1))
        self.logs = {}
        self.rows = {}
        for role, base in (("observer", 10), ("owner", 20)):
            def entity(offset, owner, net):
                return dict(owner=owner, net_id=net, handle=base + offset, alive=1,
                            state_ms=0xFFFFFF00, age_ms=30, pos=[0, 0, 0])

            seated = dict(officer=entity(1, 0, 45), suspect=entity(2, 0, 46), victim=entity(3, 1, 0),
                          vehicle_model=523, seat=-1, patrol_seat=1, foot=0, slots=[-1] * 5, child=-1)
            self.rows[role] = [seated | dict(event="seeded")]
            prefix = (f"seq=123 victim=1:0000/{base+3} suspect=0:002e/{base+2} cop=0:002d/{base+1} "
                      "branch=short d=10.4 status=7 ")
            outcomes = ["nominated"] if role == "observer" else ["issued", "confirmed", "finished"]
            self.logs[role] = [prefix + outcome for outcome in outcomes]
        self.observer, self.owner = self.rows["observer"], self.rows["owner"]
        mirror, driver = self.observer[0], self.owner[0]
        self.observer.insert(0, mirror | dict(event="pair resolved"))
        self.observer.append(mirror | dict(event="synthetic damage", elapsed_ms=11000))
        self.owner.append(driver | dict(event="pair announced"))
        self.packet = list(struct.pack("<BBIHHHIBB", 1, 0, 123, 0, 46, 45, 0xFFFFFF00, 0, 0))
        self.receipt = driver | dict(event="nomination received", packet=self.packet, received_ms=744, sender=1)
        self.owner.append(self.receipt)

    def fresh(self):
        mirror = self.observer[0] | dict(foot=1, seat=-2, patrol_seat=0)
        moved = mirror | dict(officer=mirror["officer"] | dict(pos=[1, 0, 0]))
        self.observer.extend([mirror | dict(event="mirror exited", elapsed_ms=12000),
                              mirror | dict(event="mirror walk start", game_ms=3000),
                              moved | dict(event="mirror converged", game_ms=3600, walk_m=1),
                              moved | dict(event="all conditions satisfied"), dict(event="removed")])
        driver = self.owner[0]
        walk = driver | dict(foot=1, seat=-2, patrol_seat=0, slots=[-1] * 4 + [912],
                             status=7, move=4, busy=0, eligible=1, step="patrol")
        self.owner.extend([driver | dict(event="assign", selected=21, assigned_target=22, token=5),
                           driver | dict(event="transition", slots=[-1] * 3 + [1000, 709], child=704, target=22),
                           walk | dict(event="transition", slots=[-1] * 3 + [1000, 912], target=22),
                           walk | dict(event="retire", retire_mode=2),
                           walk | dict(event="walk start", game_ms=1000),
                           walk | dict(event="patrol confirmed", game_ms=1800, walk_m=1.5,
                                       officer=driver["officer"] | dict(pos=[1.5, 0, 0])),
                           walk | dict(event="all conditions satisfied"), dict(event="removed")])

    def compare(self):
        fair_police.compare_pair(self.report, self.results, self.rows, self.logs)
        self.assertEqual(self.report["verdict"], "PASS")

    def test_first_disagreement_even_if_both_probes_pass(self):
        self.fresh()
        self.compare()
        self.assertEqual(self.report["owner_age_ms"], 1000)
        for row, key, wrong, step in (
            (self.observer[0], "suspect", self.observer[0]["officer"], "pair-identity"),
            (self.logs, "observer", self.logs["observer"] * 2, "nomination"),
            (self.receipt, "sender", 0, "receipt"),
            (self.receipt, "packet", self.packet[:2] + [4] + self.packet[3:], "receipt"),
            (self.logs, "owner", [], "owner-decision"),
            (self.owner[3], "assigned_target", 12, "assignment"),
            (self.owner[4], "officer", self.owner[4]["officer"] | dict(owner=1, net_id=78), "ownership"),
            (self.owner[4], "child", -1, "owner-exit"),
            (self.observer[3], "foot", 0, "mirror-exit"),
            (self.owner[-3], "walk_m", 15, "patrol"),
            (self.observer[-3], "walk_m", 2, "convergence"),
            (self.owner[-2], "officer", self.owner[-2]["officer"] | dict(pos=[8, 0, 0]), "convergence"),
        ):
            with self.subTest(step=step, field=key):
                original, row[key] = row[key], wrong
                with self.assertRaises(ValueError):
                    self.compare()
                self.assertEqual(self.report["step"], step)
                row[key] = original

    def test_slow_load_report_is_not_a_crash(self):
        """A 15.7 s load ended a run on 2026-12-26: the watchdog had written crash.log and the game went on."""
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            games = [root / "a", root / "b"]
            for game in games:
                (game / "coop").mkdir(parents=True)
                for name in ("coop.asi", "gta.asi"):
                    (game / name).write_bytes(b"x")
                (game / "scripts").mkdir()
                (game / "coop/crash.log").write_text("==== main thread not responding ====")
                (game / "coop/coop.log").write_text("ERR Main thread not responding at 00731880 - stack written to crash.log\n")
                (game / "result.json").write_text("{}")
            infos = iter((0, 1))

            def ready(game, *args, **kwargs):
                side = next(infos)
                (game / "ready.json").write_text(json.dumps(dict(pid=7, local=side, host=int(not side))))

            def launch(without=(), pids=lambda job: [7]):
                nonlocal infos
                infos = iter((0, 1))
                pool = iter(games)
                for game in games:
                    (game / "request.txt").unlink(missing_ok=True)
                shutil.rmtree(root / "out", ignore_errors=True)
                (root / "out").mkdir()
                report = dict(observer="host", scenario="x/y", run_id="0" * 32,
                              sha256=dict(plugin=pair.host.sha(root / "mod"), client=pair.host.sha(games[0] / "coop.asi")))
                with mock.patch.multiple(pair.host, sandbox=lambda *a, **k: nullcontext(next(pool)),
                                         evidence=lambda *a, **k: nullcontext(), process=lambda game: nullcontext(game),
                                         wait=ready, pids=pids, connection=lambda: (1, "p")):
                    pair.launch(None, None, SimpleNamespace(plugin="Mod", outputs=(), without_mod=without), root / "mod", root / "out", report, 5)

            (root / "mod").write_bytes(b"mod")
            self.assertFalse(pair.host.crashed(games[0]))
            launch({("x/y", "owner")})  # a client that plays without the mod: the host observes, so that is the guest
            self.assertEqual([(game / "scripts/Mod.asi").exists() for game in games], [True, False])
            launch()
            self.assertTrue((games[1] / "scripts/Mod.asi").exists())
            with (games[0] / "coop/coop.log").open("a") as log:
                log.write("ERR Exception C0000005 at x (first-chance) - see crash.log\n")
            self.assertFalse(pair.host.crashed(games[0]))
            with self.assertRaisesRegex(ChildProcessError, "owner exited or crashed"):
                launch(pids=lambda job: [] if job is games[1] and (job / "request.txt").exists() else [7])
            with (games[1] / "coop/coop.log").open("a") as log:
                log.write("ERR Exception C0000005 at x (unhandled) - see crash.log\n")
            self.assertTrue(pair.host.crashed(games[1]))
            with self.assertRaisesRegex(ChildProcessError, "owner exited or crashed"):
                launch()

    def test_sandbox_verbose_log_opt_in(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            inst, bins = root / "inst", root / "bin"
            for name in pair.host.ASSETS:
                (inst / name).mkdir(parents=True)
            for name in ("gta_sa.exe", "Play-Modpack.cmd", "eax.dll", "ogg.dll", "vorbis.dll",
                         "vorbisFile.dll", "vorbisHooked.dll", "stream.ini"):
                (inst / name).write_bytes(b"x")
            bins.mkdir()
            (bins / "coop.dll").write_bytes(b"c")
            (bins / "coop-server.exe").write_bytes(b"s")
            with mock.patch.object(pair.host, "BIN", bins):
                with mock.patch.dict(os.environ, {}, clear=False):
                    os.environ.pop("SA_COOP_TEST_VERBOSE_LOG", None)
                    with pair.host.sandbox(inst, None, session=(1, "p")) as game:
                        ini = (game / "coop/coop.ini").read_text(encoding="utf-8")
                    self.assertNotIn("verbose_log=", ini)
                with mock.patch.dict(os.environ, {"SA_COOP_TEST_VERBOSE_LOG": "1"}, clear=False):
                    with pair.host.sandbox(inst, None, session=(1, "p")) as game:
                        ini = (game / "coop/coop.ini").read_text(encoding="utf-8")
                    self.assertIn("[debug]\nfirewall_prompt=0\nverbose_log=1\n", ini)

    def test_stale_requires_actual_rejection_and_no_late_assignment(self):
        self.receipt["received_ms"] += 1
        self.results["owner"]["assignments"] = 0
        self.logs["owner"] = ["seq=123 status=-1 stale or unresolved"]
        self.observer.extend([self.observer[0] | dict(event="expired notification", elapsed_ms=12000),
                              self.observer[0] | dict(event="mirror still seated", elapsed_ms=13500)])
        for trace in self.rows.values():
            trace.extend([trace[0] | dict(event="all conditions satisfied"), dict(event="removed")])
        with self.assertRaisesRegex(ValueError, "stale nomination"):
            self.compare()
        self.report["network"] = {"profile": "cut"}
        self.compare()
        self.owner.insert(-2, self.receipt | dict(event="assign"))
        with self.assertRaisesRegex(ValueError, "no assignment"):
            self.compare()

    def test_swapped_process_or_mixed_player_is_invalid_evidence(self):
        run = self.report["run_id"] = "1" * 32
        suite = registry.Suite(verify_pair=lambda *args: self.fail("unrelated artifacts reached the verifier"))
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder)
            for role, client in self.report["clients"].items():
                directory = path / role
                directory.mkdir()
                local = client["local"]
                client["pid"] = 100 + local
                base = dict(run_id=run, scenario=self.report["scenario"], world=local + 3, elapsed_ms=1200)
                result = dict(**base, pid=client["pid"], scenario_ms=1000, reset_ms=10, verdict="PASS",
                              step="exit", actual="success")
                (directory / "result.json").write_text(json.dumps(result))
                rows = [dict(**base, role=role, local=local, peer=1-local, step=step, event=event)
                        for step, event in (("exit", "enter"), ("exit", "all conditions satisfied"), ("reset", "removed"))]
                (directory / "timeline.jsonl").write_text("\n".join(map(json.dumps, rows)))
            for field in ("pid", "local"):
                client = self.report["clients"]["owner"]
                client[field] += 1
                with self.assertRaisesRegex(ValueError, "wrong PID or player"):
                    pair.verify(path, self.report, suite)
                client[field] -= 1


class NetworkTests(unittest.TestCase):
    def test_seeded_one_way_profiles_and_cut_boundary(self):
        for name, profile in network.PROFILES.items():
            def sample():
                rng = random.Random(42)
                return [network.delay_ms(profile, rng, i) for i in range(1001)]
            values = sample()
            self.assertEqual(values, sample())
            if name == "cut":
                self.assertEqual(values[-2:], [-1, 0])
            if name == "loss":
                self.assertTrue(25 < values.count(-1) < 80)
            if name == "jitter":
                self.assertTrue(40 <= min(values) < max(values) <= 160)

    def _build_fixture(self, profile, direction, seed=42, activation_ns=10_000_000):
        clean = "from-guest" if direction == "to-guest" else "to-guest"
        spec = network.PROFILES[profile]
        rng = random.Random(seed)
        rows = []
        pkt = 0
        # 1 pre-arm impaired-dir packet, 1 post-arm clean-dir packet, then eligible packets.
        schedule = [(5_000_000, direction), (activation_ns + 1_000_000, clean)]
        if profile == "cut":
            schedule.extend([
                (activation_ns + 999_999_999, direction),   # just before 1000 ms -> drop
                (activation_ns + 1_000_000_000, direction), # exactly at 1000 ms -> forward
            ])
        else:
            for i in range(12):
                schedule.append((activation_ns + (i + 1) * 10_000_000, direction))
        for recv_ns, d in schedule:
            pkt += 1
            eligible = recv_ns >= activation_ns and d == direction
            delay = network.expected_delay_ms(spec, rng, recv_ns - activation_ns) if eligible else 0
            row = dict(packet=pkt, recv_ns=recv_ns, ms=round(recv_ns / 1e6, 3), direction=d, size=64, delay_ms=delay)
            if delay >= 0:
                sent_ns = recv_ns + delay * 1_000_000
                row.update(sent_ns=sent_ns, sent_ms=round(sent_ns / 1e6, 3))
            rows.append(row)
        # Emit rows in send order (out of receive order for delayed/jittered/reordered packets).
        dropped = [r for r in rows if r["delay_ms"] < 0]
        sent = sorted((r for r in rows if r["delay_ms"] >= 0), key=lambda r: (r["sent_ns"], r["packet"]))
        report = dict(
            schema_version=network.SCHEMA_VERSION,
            profile=profile,
            parameters=dict(spec),
            direction=direction,
            seed=seed,
            activation="observer seeded",
            activation_ns=activation_ns,
            armed_ack_ns=activation_ns,
            activation_ms=round(activation_ns / 1e6, 3),
            packet_log="packets.jsonl",
            packets=pkt,
        )
        return report, dropped + sent

    def test_pinned_known_answer_sequences(self):
        expected = {
            "jitter": [121, 54, 43, 134, 75, 71, 68, 57, 134, 53],
            "loss": [0, -1, 0, 0, 0, 0, 0, 0, 0, -1],
            "reorder": [0, 120, 0, 0, 0, 0, 0, 120, 0, 120],
        }
        for name, pin in expected.items():
            rng = random.Random(42)
            got = [network.expected_delay_ms(network.PROFILES[name], rng, 0) for _ in range(len(pin))]
            self.assertEqual(got, pin, name)

    def test_all_profiles_both_directions_and_out_of_order_sends(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            for profile in network.PROFILES:
                for direction in network.DIRECTIONS:
                    with self.subTest(profile=profile, direction=direction):
                        report, lines = self._build_fixture(profile, direction)
                        (root / "packets.jsonl").write_text("\n".join(json.dumps(r) for r in lines) + "\n")
                        network.verify(root, report)
                        self.assertGreater(report["affected"], 0)
                        if profile == "cut":
                            self.assertEqual((report["dropped"], report["forwarded"]), (1, 3))
                        if profile == "jitter":
                            self.assertGreater(report["reordered"], 0)
                        if profile == "reorder":
                            self.assertGreater(report["reordered"], 0)

    def test_audit_rejects_mislabeled_tampered_and_legacy_logs(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)

            def write(lines):
                (root / "packets.jsonl").write_text("\n".join(json.dumps(r) for r in lines) + "\n")

            # Cut mislabeled as delay.
            cut_report, cut_lines = self._build_fixture("cut", "from-guest")
            write(cut_lines)
            with self.assertRaisesRegex(ValueError, "parameters mismatch"):
                network.verify(root, cut_report | dict(profile="delay"))
            with self.assertRaisesRegex(ValueError, "expected delay 150 ms"):
                network.verify(root, cut_report | dict(profile="delay", parameters=dict(network.PROFILES["delay"])))

            # Shifted activation boundary changes eligibility.
            with self.assertRaisesRegex(ValueError, "activation boundary mismatch"):
                network.verify(root, cut_report | dict(activation_ns=0))
            with self.assertRaisesRegex(ValueError, "eligible=True"):
                network.verify(root, cut_report | dict(activation_ns=0, armed_ack_ns=0))

            # Altered parameters.
            with self.assertRaisesRegex(ValueError, "parameters mismatch"):
                network.verify(root, cut_report | dict(parameters={"cut_ms": 500}))

            # Legacy v1 log marked unverifiable.
            legacy = dict(cut_report)
            legacy.pop("schema_version")
            with self.assertRaisesRegex(ValueError, "unverifiable"):
                network.verify(root, legacy)

            # Incorrect seeded decision on loss.
            loss_report, loss_lines = self._build_fixture("loss", "to-guest", seed=42)
            bad_seed = [dict(r) for r in loss_lines]
            write(bad_seed)
            with self.assertRaisesRegex(ValueError, "expected drop.*observed forward"):
                network.verify(root, loss_report | dict(seed=43))

            # Dropped-and-sent terminal state conflict.
            bad_drop = [dict(r) for r in loss_lines]
            next(r for r in bad_drop if r["delay_ms"] < 0).update(sent_ns=123456, sent_ms=0.123)
            write(bad_drop)
            with self.assertRaisesRegex(ValueError, "dropped terminal state"):
                network.verify(root, loss_report)

            # Duplicate packet ID.
            write(loss_lines + [loss_lines[0]])
            with self.assertRaisesRegex(ValueError, "duplicate packet"):
                network.verify(root, loss_report)

            # Early send on delay.
            delay_report, delay_lines = self._build_fixture("delay", "to-guest")
            early = [dict(r) for r in delay_lines]
            target = next(r for r in early if r["delay_ms"] > 0)
            target["sent_ns"] -= 1
            write(early)
            with self.assertRaisesRegex(ValueError, "early send"):
                network.verify(root, delay_report)

            # Queue of unsent pending packets alone does not satisfy delay delivery.
            pending_only = [dict(r) for r in delay_lines]
            for r in pending_only:
                if r["delay_ms"] > 0:
                    r.pop("sent_ns", None)
                    r.pop("sent_ms", None)
                    r["pending"] = True
            write(pending_only)
            with self.assertRaisesRegex(ValueError, "did not deliver any delayed packet"):
                network.verify(root, delay_report)

            # Reorder with no overtaking (every delayed packet sent after all later packets waited longer).
            reorder_report, reorder_lines = self._build_fixture("reorder", "to-guest", seed=42)
            no_overtake = []
            cursor = 0
            for r in sorted(reorder_lines, key=lambda x: x["packet"]):
                c = dict(r)
                cursor = max(cursor, c["recv_ns"] + c["delay_ms"] * 1_000_000)
                c["sent_ns"] = cursor
                c["sent_ms"] = round(cursor / 1e6, 3)
                no_overtake.append(c)
            write(no_overtake)
            with self.assertRaisesRegex(ValueError, "did not produce any overtaking"):
                network.verify(root, reorder_report)

    def test_loopback_relay_is_clean_until_armed_and_does_not_log_payloads(self):
        report = dict(profile="cut", direction="from-guest", seed=3)
        with tempfile.TemporaryDirectory() as folder, socket.socket(type=socket.SOCK_DGRAM) as server, \
                socket.socket(type=socket.SOCK_DGRAM) as guest:
            server.bind(("127.0.0.1", 0))
            server.settimeout(2)
            guest.settimeout(2)
            with network.relay((server.getsockname()[1], "private"), Path(folder), report) as (proxy, session):
                addr = ("127.0.0.1", session[0])
                guest.sendto(b"private", addr)
                self.assertEqual(server.recvfrom(100), (b"private", addr))
                proxy.activate()
                guest.sendto(b"discard", addr)
                server.sendto(b"still online", addr)
                self.assertEqual(guest.recvfrom(100), (b"still online", addr))
            text = (Path(folder) / report["packet_log"]).read_text()
            self.assertNotIn("private", text)
            network.verify(Path(folder), report)
            self.assertEqual((report["forwarded"], report["dropped"]), (2, 1))
            with self.assertRaisesRegex(ValueError, "eligible=False"):
                network.verify(Path(folder), report | dict(direction="to-guest"))
            self.assertEqual([r["direction"] for r in map(json.loads, text.splitlines()) if r["delay_ms"] < 0],
                             ["from-guest"])
