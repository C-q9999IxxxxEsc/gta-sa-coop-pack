import json
from pathlib import Path
import random
import socket
import struct
import tempfile
import unittest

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
            with self.assertRaisesRegex(ValueError, "wrong direction"):
                network.verify(Path(folder), report | dict(direction="to-guest"))
            self.assertEqual([r["direction"] for r in map(json.loads, text.splitlines()) if r["delay_ms"] < 0],
                             ["from-guest"])
