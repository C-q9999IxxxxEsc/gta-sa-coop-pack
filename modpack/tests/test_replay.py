import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

from tools.gameplay_tests import capture, gasoline, manifests, native, properties


class ReplayTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.catalog = native.suites()
        self.station = native.TESTS / "station-price.gfl"

    def test_select_one_adapter_and_ignore_secondary_snapshots(self):
        (self.root / "snapshot.fpf").touch()
        with self.assertRaisesRegex(ValueError, "found 0"):
            native.resolve_capture(self.root, self.catalog)
        path = self.root / "fuel.gfl"
        path.touch()
        self.assertEqual(native.resolve_capture(self.root, self.catalog), ("gasoline", path))
        (self.root / "dispatch.fpf").touch()
        with self.assertRaisesRegex(ValueError, "found 2"):
            native.resolve_capture(self.root, self.catalog)
        self.assertEqual(native.resolve_capture(self.station, self.catalog)[0], "gasoline")
        self.assertEqual(native.affected(self.catalog, ["modpack/tests/drain.gfl"]), ["replay"])

    def test_capture_is_bound_to_run_scenario_vehicle_and_clock(self):
        data = self.station.read_bytes()
        _, run, handle, _, _, ticks, _, _ = capture.HEADER.unpack_from(data)
        offset = capture.HEADER.size + (ticks - 1) * 188
        now, = struct.unpack_from("<I", data, offset + 8)
        net, = struct.unpack_from("<H", data, offset + 64)
        world, = struct.unpack_from("<I", data, offset)
        result = dict(run_id=run.decode(), scenario=gasoline.STATION, world=world)
        last = dict(veh_handle=handle, tick=ticks, tick_ms=now, event="fuel state", net_id=net, hold=0)
        self.assertEqual(gasoline.capture(self.station, result, [last])["ticks"], ticks)
        for field in ("veh_handle", "net_id", "tick_ms", "tick"):
            with self.subTest(field=field), self.assertRaises(ValueError):
                gasoline.capture(self.station, result, [last | {field: last[field] + 1}])
        for change in (dict(run_id="0" * 32), dict(scenario=gasoline.DRAIN), dict(world=world + 1)):
            with self.assertRaisesRegex(ValueError, "unrelated"):
                gasoline.capture(self.station, result | change, [last])

    @unittest.skipUnless(os.name == "nt" and native.build.CXX.exists(), "requires llvm-mingw")
    def test_saved_regressions(self):
        self.assertEqual(native.regressions(self.catalog), 0)

    @unittest.skipUnless(os.name == "nt" and native.build.CXX.exists(), "requires llvm-mingw")
    def test_paired_decisions_are_independent_and_the_packet_is_pinned(self):
        suite = self.catalog["fair_police"]
        fixed = native.binary("fair_police", suite, replay=True)
        for role, mutation, message in (("observer", "on-foot-only", b"nomination:"),
                                        ("owner", "cancel-patrol", b"unexpected retirement mode")):
            spec = next(m for m in suite.mutations if m.name == mutation)
            variant, _ = properties.variant(spec, self.root / role)
            bad = native.binary("fair_police", suite, replay=True, source=variant)
            reduced = self.root / f"{role}.fpf"
            for args in ([native.TESTS / f"pair-{role}.fpf", reduced], [reduced]):
                result = subprocess.run([bad, *args], capture_output=True, timeout=10)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(message, result.stdout)
            output = subprocess.check_output([fixed, reduced], timeout=10)
            self.assertIn(b"1 nomination(s)" if role == "observer" else b"1 assignment(s)", output)

        # A checksum-valid file from a different sender must be rejected before dispatch.
        data = bytearray(reduced.read_bytes())
        offset = capture.HEADER.size
        for _ in range(capture.HEADER.unpack_from(data)[-1]):
            offset += 128
            for size in (44, 19, 52, 12, 32, 8):
                count, = struct.unpack_from("<I", data, offset)
                offset += 4
                if size == 19 and count:
                    data[offset] ^= 1
                offset += count * size
        struct.pack_into("<I", data, len(data) - 4, capture.checksum(data[:-4]))
        reduced.write_bytes(data)
        result = subprocess.run([fixed, reduced], capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 2)
        self.assertIn(b"wrong nomination identities", result.stderr)

    @unittest.skipUnless(os.name == "nt" and native.build.CXX.exists(), "requires llvm-mingw")
    def test_expired_nomination_exercises_alternate_lookups_before_assignment(self):
        suite = self.catalog["fair_police"]
        spec = manifests.Mutation(name="ignore-expiry", source=suite.replay.source,
                                  before="frame.now - n.observed > 1000", after="frame.now - n.observed > 3000",
                                  case="replay", assertion="no-stale-assignment")
        variant, _ = properties.variant(spec, self.root)
        bad = native.binary("fair_police", suite, replay=True, source=variant)
        path = native.TESTS / "pair-expiry.fpf"
        result = subprocess.run([bad, path], capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn(b"invalid assignment", result.stdout)
        fixed = native.binary("fair_police", suite, replay=True)
        self.assertIn(b"PASS stale rejection", subprocess.check_output([fixed, path], timeout=10))

    @unittest.skipUnless(os.name == "nt" and native.build.CXX.exists(), "requires llvm-mingw")
    def test_driver_selection_reduction_does_not_leave_an_unfinished_retirement(self):
        suite = self.catalog["fair_police"]
        spec = next(m for m in suite.mutations if m.name == "on-foot-only")
        variant, _ = properties.variant(spec, self.root)
        bad = native.binary("fair_police", suite, replay=True, source=variant)
        fixed = native.binary("fair_police", suite, replay=True)
        reduced = self.root / "selection.fpf"
        for args in ([native.TESTS / "car-retirement.fpf", reduced], [reduced]):
            result = subprocess.run([bad, *args], capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn(b"no officer", result.stdout)
        self.assertIn(b"PASS selection /", subprocess.check_output([fixed, reduced], timeout=10))

    @unittest.skipUnless(os.name == "nt" and native.build.CXX.exists(), "requires llvm-mingw")
    def test_incomplete_corrupt_and_wrong_identity_are_setup_errors(self):
        exe = native.binary("gasoline", self.catalog["gasoline"], replay=True)
        data = self.station.read_bytes()

        def altered(offset, fmt, value):
            wrong = bytearray(data)
            struct.pack_into(fmt, wrong, offset, value)
            struct.pack_into("<I", wrong, len(wrong) - 4, capture.checksum(wrong[:-4]))
            return wrong

        # Exercise semantic validation even when the file has a valid checksum.
        last = len(data) - 4 - gasoline.SAMPLE.size
        for bad in (data[:-1], data + b"x", altered(56, "<I", 1), data[:-1] + bytes([data[-1] ^ 1]),
                    altered(40, "<i", 12345), altered(last + 8, "<I", 1), altered(last + 186, "b", -1),
                    altered(last + 172, "<I", 777), altered(last + 68, "B", 2)):
            path = self.root / "bad.gfl"
            path.write_bytes(bad)
            reduced = self.root / "bad-reduced.gfl"
            result = subprocess.run([exe, path, reduced], capture_output=True, timeout=5)
            self.assertEqual(result.returncode, 2)
            self.assertIn(b"SETUP_ERROR", result.stderr)
            self.assertFalse(reduced.exists())

    @unittest.skipUnless(os.name == "nt" and native.build.CXX.exists(), "requires llvm-mingw")
    def test_station_mutation_reproduces_and_shrinks_without_replaying_bad_balances(self):
        suite = self.catalog["gasoline"]
        spec = next(m for m in suite.mutations if m.name == "station-price")
        variant, _ = properties.variant(spec, self.root)
        bad = native.binary("gasoline", suite, replay=True, source=variant)
        fixed = native.binary("gasoline", suite, replay=True)
        reduced = self.root / "reduced.gfl"
        failure = b"station-price at tick 27: expected -20, observed -200"
        for args in ([self.station, reduced], [reduced]):
            result = subprocess.run([bad, *args], capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn(failure, result.stdout)
        self.assertLess(reduced.stat().st_size, self.station.stat().st_size)
        self.assertIn(b"27 ticks / 1 payment(s), $20", subprocess.check_output([fixed, reduced], timeout=10))
        self.assertIn(b"16 payment(s), $320", subprocess.check_output([fixed, self.station], timeout=10))
