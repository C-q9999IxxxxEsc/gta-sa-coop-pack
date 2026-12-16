"""Include the standalone C++ programs in the same unittest discovery as CI."""
import os
from pathlib import Path
import subprocess
import unittest

from tools.gameplay_tests import native


class NativeTests(unittest.TestCase):
    def test_every_cpp_has_a_runner_or_fixture_role(self):
        programs = [p for suite in native.suites().values() for p in (suite.entry, suite.fixture) if p]
        self.assertCountEqual(Path(__file__).parent.glob("test_*.cpp"), programs)

    @unittest.skipUnless(os.name == "nt" and native.build.CXX.exists(), "requires llvm-mingw")
    def test_standalone_suites(self):
        catalog = native.suites()
        for name in catalog:
            with self.subTest(suite=name):
                self.assertEqual(native.run_suite(name, catalog=catalog), 0)

    @unittest.skipUnless(os.name == "nt" and native.build.CXX.exists(), "requires llvm-mingw")
    def test_filter_real_programs_and_reject_empty_selections(self):
        catalog = native.suites()
        names = list(native.list_native(catalog))
        self.assertIn("gasoline/station-price-and-restart", names)
        self.assertIn("fair-police/driver-exit", names)
        self.assertIn("hot-reload", names)
        self.assertNotIn("hot-mod", names)
        self.assertEqual(native.select(catalog, "hot_reload"), [("hot_reload", "")])
        self.assertEqual(native.select(catalog, "eligibility"),
                         [("fair_police", "eligibility"), ("gasoline", "eligibility")])
        for query in ("gasoline/driver-exit", "pigeons/station", "missing-case", "gasoline/"):
            with self.assertRaisesRegex(ValueError, "No native"):
                native.select(catalog, query)
        for query, expected in (("driver-exit", ["driver-exit"]),
                                ("gasoline/station", ["station-refuel-zones", "station-price-and-restart"])):
            (name, pattern), = native.select(catalog, query)
            program = native.binary(name, catalog[name])
            output = subprocess.check_output([program, pattern], text=True, timeout=15)
            self.assertEqual(output.splitlines(), expected)
