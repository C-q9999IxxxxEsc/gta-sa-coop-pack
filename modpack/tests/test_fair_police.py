import os
from pathlib import Path
import subprocess
import tempfile
import unittest


@unittest.skipUnless(os.name == "nt", "uses the pack's Windows toolchain")
class FairPoliceTests(unittest.TestCase):
    def setUp(self):
        from tools.build import CXX
        if not CXX.exists():
            self.skipTest("llvm-mingw not installed")
        from tools.gameplay_tests import native
        self.native = native

    def test_dispatch_and_relay(self):
        self.assertEqual(self.native.run_suite("fair_police"), 0)

    def test_saved_driver_regressions(self):
        self.assertEqual(self.native.run_suite("replay"), 0)

    def test_invalid_capture_never_becomes_a_gameplay_failure(self):
        exe = self.native.police_binary(True)
        data = (self.native.TESTS / "bike-055.fpf").read_bytes()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "bad.fpf"
            for bad in (data[:-1], data + b"x", data[:56] + b"\1" + data[57:]):
                path.write_bytes(bad)
                result = subprocess.run([exe, path], capture_output=True, timeout=5)
                self.assertEqual(result.returncode, 2)
                self.assertIn(b"SETUP_ERROR", result.stderr)
