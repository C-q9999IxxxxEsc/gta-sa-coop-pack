"""Include the standalone C++ programs in the same unittest discovery as CI."""
import os
from pathlib import Path
import unittest

from tools.gameplay_tests import native


class NativeTests(unittest.TestCase):
    def test_every_cpp_has_a_runner_or_fixture_role(self):
        expected = {*native.SUITES, "fair_police", "hot_mod"}
        self.assertEqual({p.stem[5:] for p in Path(__file__).parent.glob("test_*.cpp")}, expected)

    @unittest.skipUnless(os.name == "nt" and native.build.CXX.exists(), "requires llvm-mingw")
    def test_standalone_suites(self):
        for name in native.SUITES:
            with self.subTest(suite=name):
                self.assertEqual(native.run_suite(name), 0)
