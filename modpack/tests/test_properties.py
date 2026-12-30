from dataclasses import replace
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from tools.gameplay_tests import native, properties


class PropertyTests(unittest.TestCase):
    def setUp(self):
        self.catalog = native.suites()
        self.police = self.catalog["fair_police"]
        self.seat = next(m for m in self.police.mutations if m.name == "on-foot-only")

    def test_bad_filter_and_invalid_seed_range_cannot_pass_without_trials(self):
        for name, seed, trials in (("other", 0, 1), ("fair-police/typo", 0, 1),
                                   ("", -1, 1), ("", 0, 0), ("", 2**32 - 1, 2)):
            with self.subTest(name=name, seed=seed, trials=trials), self.assertRaises(ValueError):
                properties.run(self.catalog, name, True, seed, trials)

    def test_ambiguous_or_obsolete_source_cannot_produce_a_variant(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "dispatch.cpp"
            for text in ("gone", self.seat.before * 2):
                path.write_text(text)
                with self.assertRaisesRegex(ValueError, "exactly one"):
                    properties.variant(replace(self.seat, source=path), path.parent / "output")
                self.assertEqual(path.read_text(), text)

    def test_crash_empty_success_and_unrelated_failure_are_not_detections(self):
        case = self.seat.case
        failure = dict(case=case, seed=3, assertion="assignment-count", expected=1, actual=0, inputs={"mobility": 1})
        for status, data in ((3, failure), (0, {}), (1, {}), (1, failure | dict(case="other")),
                             (1, failure | dict(seed=4)), (1, failure | dict(actual=1))):
            process = subprocess.CompletedProcess([], status, json.dumps(data), "")
            with self.subTest(data=data), patch.object(subprocess, "run", return_value=process):
                with self.assertRaises((ValueError, RuntimeError)):
                    properties.execute("fake", case, 3, 1)

    def test_bad_control_or_nonrepeatable_failure_cannot_pass(self):
        failure = dict(case=self.seat.case, seed=3, assertion="assignment-count", expected=1, actual=0,
                       inputs={"mobility": 1})
        with patch.object(native, "binary", return_value="fake"):
            for repeat, expected in ((failure, "BASELINE_FAILED"), (None, "SETUP_ERROR")):
                with patch.object(properties, "execute", side_effect=[failure, repeat]):
                    result = properties.run(self.catalog, "fair-police/on-foot-only", True, 0, 10)
                    self.assertNotEqual(result["verdict"], "PASS")
                    self.assertEqual(result["checks"][0]["status"], expected)

    @unittest.skipUnless(os.name == "nt" and native.build.CXX.exists(), "requires llvm-mingw")
    def test_all_registered_mutations_have_reproducible_counterexamples(self):
        sources = {m.source: native.digest(m.source) for suite in self.catalog.values() for m in suite.mutations}
        report = properties.run(self.catalog, "", True, 0, 128)
        self.assertEqual(report["verdict"], "PASS", report)
        self.assertEqual({p: native.digest(p) for p in sources}, sources)
        checks = {c["name"]: c for c in report["checks"]}
        self.assertEqual(set(c["status"] for c in checks.values()), {"DETECTED"})
        price = checks["gasoline/station-price"]["divergence"]
        self.assertEqual((price["assertion"], price["expected"], price["actual"]), ("station-price", -20, -200))
        self.assertIn("fair-police/cancel-patrol", checks)
        shifted = checks["self-driving/shift-start"]
        self.assertEqual(shifted["test"], "modpack/tests/driving/src/cases.rs")
        self.assertEqual(shifted["divergence"]["seed"], 0)
        self.assertEqual(shifted["divergence"]["assertion"], "starts-at-the-car")
        self.assertIsNone(properties.execute(native.build.planner_rust.program(native.build.planner_rust.LAB),
                                             "property-rollouts", 0, 1))

    @unittest.skipUnless(os.name == "nt" and native.build.CXX.exists(), "requires llvm-mingw")
    def test_seed_selection_and_wrong_assertion_controls(self):
        # Seed 0 never needs a seated officer. Seed 3 must select one.
        for seed, assertion, status in ((0, self.seat.assertion, "SURVIVED"), (3, "other", "WRONG_FAILURE"),
                                        (3, self.seat.assertion, "DETECTED")):
            suite = replace(self.police, mutations=(replace(self.seat, assertion=assertion),))
            report = properties.run({"fair_police": suite}, "fair-police/on-foot-only", True, seed, 1)
            self.assertEqual(report["checks"][0]["status"], status)
            self.assertEqual(report["verdict"], "PASS" if status == "DETECTED" else "FAIL")
