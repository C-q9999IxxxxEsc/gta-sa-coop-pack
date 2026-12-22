import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

from tools.gameplay_tests import capture, fair_police, gasoline, manifests, native, properties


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

    @unittest.skipUnless(os.name == "nt" and native.build.CXX.exists(), "requires llvm-mingw")
    def test_validate_accepts_real_captures_and_rejects_malformed_or_truncated(self):
        # 1. Valid solo, paired fresh, paired stale, and fuel captures via --validate.
        for name, expected_role, expected_stale in (
            ("car-retirement.fpf", "solo", False),
            ("pair-observer.fpf", "observer", False),
            ("pair-owner.fpf", "owner", False),
            ("pair-expiry.fpf", "owner", True),
        ):
            with self.subTest(fixture=name):
                meta = capture.validate("fair_police", native.TESTS / name)
                self.assertEqual(meta["role"], expected_role)
                self.assertEqual(meta["stale"], expected_stale)
                if expected_role == "owner":
                    self.assertTrue(meta["has_receipt"])
        fuel_meta = capture.validate("gasoline", self.station)
        self.assertEqual(fuel_meta["scenario"], gasoline.KINDS[gasoline.STATION])
        self.assertEqual(fuel_meta["prefix"], 0)

        # 2. Fair Police public capture() rejects zeroed payload, truncation,
        # trailing bytes, bad marker order, and wrong role.
        raw = (native.TESTS / "car-retirement.fpf").read_bytes()
        _, run, model, victim, suspect, officer, _, ticks = capture.HEADER.unpack_from(raw)
        valid_meta = capture.validate("fair_police", native.TESTS / "car-retirement.fpf")
        hit = dict(world=valid_meta["world"], vehicle_model=model,
                   victim={"handle": victim}, suspect={"handle": suspect}, officer={"handle": officer})

        info = fair_police.capture(native.TESTS / "car-retirement.fpf", run.decode(), hit)
        self.assertEqual(info["metadata"]["role"], "solo")

        def write_fp(name, payload_bytes):
            p = self.root / name
            p.write_bytes(payload_bytes)
            return p

        def rechecksum(buf):
            buf = bytearray(buf)
            struct.pack_into("<I", buf, len(buf) - 4, capture.checksum(buf[:-4]))
            return bytes(buf)

        # Zeroed payload with valid checksum.
        zeroed = bytearray(raw)
        zeroed[capture.HEADER.size:-4] = bytes(len(raw) - capture.HEADER.size - 4)
        with self.assertRaisesRegex(ValueError, "invalid frame|marker|length mismatch"):
            fair_police.capture(write_fp("zeroed.fpf", rechecksum(zeroed)), run.decode(), hit)

        # Truncation flag set with valid checksum.
        trunc = bytearray(raw)
        struct.pack_into("<I", trunc, 56, 1)
        with self.assertRaisesRegex(ValueError, "truncated"):
            fair_police.capture(write_fp("trunc.fpf", rechecksum(trunc)), run.decode(), hit)

        # Trailing byte.
        with self.assertRaisesRegex(ValueError, "checksum|trailing"):
            fair_police.capture(write_fp("trail.fpf", raw + b"\x00"), run.decode(), hit)

        # Bad marker order (flip first Normal tick marker byte after frame to EndIncident=3).
        bad_marker = bytearray(raw)
        bad_marker[capture.HEADER.size + 120] = 3
        with self.assertRaisesRegex(ValueError, "invalid marker order"):
            fair_police.capture(write_fp("marker.fpf", rechecksum(bad_marker)), run.decode(), hit)

        # Wrong role (solo capture presented as observer).
        with self.assertRaisesRegex(ValueError, "expected capture role 'observer'"):
            fair_police.capture(native.TESTS / "car-retirement.fpf", run.decode(), hit, role="observer")

        # 3. Gasoline public capture() rejects truncation flag with valid checksum.
        fuel_raw = self.station.read_bytes()
        _, frun, fhandle, _, _, fticks, _, _ = capture.HEADER.unpack_from(fuel_raw)
        foff = capture.HEADER.size + (fticks - 1) * gasoline.SAMPLE.size
        fworld, = struct.unpack_from("<I", fuel_raw, foff)
        fnow, = struct.unpack_from("<I", fuel_raw, foff + 8)
        fnet, = struct.unpack_from("<H", fuel_raw, foff + 64)
        fresult = dict(run_id=frun.decode(), scenario=gasoline.STATION, world=fworld)
        flast = dict(veh_handle=fhandle, tick=fticks, tick_ms=fnow, event="fuel state", net_id=fnet, hold=0)
        self.assertEqual(gasoline.capture(self.station, fresult, [flast])["ticks"], fticks)
        ftrunc = bytearray(fuel_raw)
        struct.pack_into("<I", ftrunc, 56, 1)
        with self.assertRaisesRegex(ValueError, "truncated"):
            gasoline.capture(write_fp("trunc.gfl", rechecksum(ftrunc)), fresult, [flast])

        # 4. Paired verify_pair rejects mismatched receipt metadata, and preserves
        # an earlier missed-nomination gameplay FAIL when owner wasn't triggered.
        obs_path = native.TESTS / "pair-observer.fpf"
        own_path = native.TESTS / "pair-owner.fpf"
        obs_meta = capture.validate("fair_police", obs_path)
        own_meta = capture.validate("fair_police", own_path)
        obs_run = capture.HEADER.unpack_from(obs_path.read_bytes())[1].decode()
        own_run = capture.HEADER.unpack_from(own_path.read_bytes())[1].decode()
        pair_dir = self.root / "pair"
        (pair_dir / "observer").mkdir(parents=True)
        (pair_dir / "owner").mkdir(parents=True)
        (pair_dir / "observer/dispatch.fpf").write_bytes(obs_path.read_bytes())
        # Rewrite owner header run_id to match observer's run_id with valid checksum.
        own_aligned = bytearray(own_path.read_bytes())
        own_aligned[8:40] = obs_run.encode("ascii")
        (pair_dir / "owner/dispatch.fpf").write_bytes(rechecksum(own_aligned))
        (pair_dir / "observer/FairPolice.log").write_text("")
        (pair_dir / "owner/FairPolice.log").write_text("")
        report = dict(run_id=obs_run, scenario="fair-police/bike-response",
                      clients=dict(observer=dict(local=obs_meta["local"], timeline="observer/timeline.jsonl"),
                                   owner=dict(local=own_meta["local"], timeline="owner/timeline.jsonl")))
        results = dict(observer=dict(verdict="FAIL", assignments=0), owner=dict(verdict="FAIL", assignments=0))

        def anchor_for(meta, event):
            return dict(
                event=event, world=meta["world"], local=meta["local"], vehicle_model=meta["model"],
                seat=-1, patrol_seat=1,
                victim=dict(owner=meta["victim_owner"], net_id=0, handle=meta["victim"], alive=1),
                suspect=dict(owner=meta["suspect_owner"], net_id=meta["suspect_net_id"], handle=meta["suspect"], alive=1),
                officer=dict(owner=meta["officer_owner"], net_id=meta["officer_net_id"], handle=meta["officer"], alive=1),
            )

        # Mismatched receipt packet raises SETUP_ERROR (ValueError).
        bad_rows = dict(
            observer=[anchor_for(obs_meta, "pair resolved"), anchor_for(obs_meta, "seeded"),
                      anchor_for(obs_meta, "synthetic damage")],
            owner=[anchor_for(own_meta, "pair announced"),
                   anchor_for(own_meta, "nomination received") | dict(
                       sender=own_meta["sender"] ^ 1, packet=own_meta["packet"], received_ms=own_meta["received_ms"])],
        )
        with self.assertRaisesRegex(ValueError, "decoded receipt disagrees"):
            fair_police.verify_pair(pair_dir, report, results, bad_rows)

        # Missed nomination with untriggered owner keeps gameplay FAIL at 'nomination'.
        # Use a matching synthetic pair-identity anchor while owner's capture is untriggered.
        own_missed_anchor = anchor_for(obs_meta, "pair announced") | dict(
            world=own_meta["world"], local=1,
            victim=dict(owner=obs_meta["victim_owner"], net_id=0, handle=own_meta["victim"], alive=1),
            suspect=dict(owner=obs_meta["suspect_owner"], net_id=obs_meta["suspect_net_id"], handle=own_meta["suspect"], alive=1),
            officer=dict(owner=obs_meta["officer_owner"], net_id=obs_meta["officer_net_id"], handle=own_meta["officer"], alive=1),
        )
        missed_report = dict(run_id=obs_run, scenario="fair-police/bike-response",
                             clients=dict(observer=dict(local=obs_meta["local"], timeline="observer/timeline.jsonl"),
                                          owner=dict(local=1, timeline="owner/timeline.jsonl")))
        missed_rows = dict(
            observer=[anchor_for(obs_meta, "pair resolved"), anchor_for(obs_meta, "seeded"),
                      anchor_for(obs_meta, "synthetic damage")],
            owner=[own_missed_anchor],
        )
        fair_police.verify_pair(pair_dir, missed_report, results, missed_rows)
        self.assertEqual(missed_report["verdict"], "FAIL")
        self.assertEqual(missed_report["step"], "nomination")
        self.assertFalse(missed_report["clients"]["owner"]["capture"]["triggered"])
