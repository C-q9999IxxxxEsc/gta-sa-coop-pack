import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class FairPoliceTests(unittest.TestCase):
    @unittest.skipUnless(os.name == "nt", "uses the pack's Windows toolchain")
    def test_dispatch_and_relay(self):
        from tools.build import CXX
        if not CXX.exists():
            self.skipTest("llvm-mingw not installed")
        mod = ROOT / "modpack/mods/fair-police"
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "dispatch.exe"
            subprocess.run([CXX, "-std=c++20", "-static", "-I", mod, "-I", ROOT / "src/client/shared/api",
                            mod / "dispatch.cpp", mod / "coop_sync.cpp", Path(__file__).with_suffix(".cpp"),
                            "-o", exe], check=True)
            subprocess.run([exe], check=True, timeout=15)
