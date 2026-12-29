"""Exercise the Blood sources and the boundary used by the offline runner."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from tools import blood_driver
from tools.gameplay_tests import blood_tests, native, properties


@unittest.skipUnless(os.name == 'nt' and native.build.CXX.exists(), 'requires Windows and llvm-mingw')
class DrivingLabTests(unittest.TestCase):
    def test_vm(self):
        blood = blood_driver.executable()
        for package in blood_tests.VM:
            with self.subTest(package=package.name):
                blood_tests.check(blood, package)
                subprocess.run([blood, 'test', '--engine', 'vm', '--offline'], cwd=package, timeout=60, check=True)

    def test_native_blood_properties(self):
        # The default native batch covers seeds 0..127 at most. Exercise a
        # separate seed via Blood's own test runner, including its process ABI.
        native.binary('self_driving', native.suites()['self_driving'])
        blood_tests.planner_tests('--seed', '128', '--skip-tag', 'hard')

    def test_survey_reports_every_seed(self):
        rows = native.survey('gauntlet', 0, 8)
        self.assertEqual([r['seed'] for r in rows], list(range(8)))
        self.assertTrue(all(1 <= r['inputs']['level'] <= 5 for r in rows))
        with self.assertRaises(ValueError):
            native.survey('typo', 0, 1)

    def test_registered_properties_and_last_seed(self):
        suite = native.suites()['self_driving']
        names = native.case_names('self_driving', suite)
        expected = 'context clear-of-scenery rollouts more-obstacles paths forecasts follower journey ' \
                   'hill-scenery moving-scenery crossing-traffic boxed-in beside-the-route'
        self.assertTrue({'property-' + name for name in expected.split()}.issubset(names))
        exe = native.binary('self_driving', suite)
        self.assertIsNone(properties.execute(exe, 'property-paths', 2**32 - 1, 1))
        bad = subprocess.run([exe, '--property', 'property-paths', str(2**32 - 1), '2'], capture_output=True)
        self.assertNotEqual(bad.returncode, 0)


class CacheTests(unittest.TestCase):
    def test_header_content_invalidates_only_its_consumers(self):
        # No toolchain or timestamp sleeps. Simulate Clang's dependency files.
        with tempfile.TemporaryDirectory() as tmp, patch.object(native, 'OUT', Path(tmp)):
            a, b, header = (Path(tmp) / s for s in ('a.cpp', 'b.cpp', 'a.h'))
            for path in (a, b, header):
                path.write_bytes(b'old')
            built = []

            def compile_one(source, obj, flags, is_c):
                built.append(Path(source))
                dep = str(header).replace(' ', '\\ ') if Path(source) == a else ''
                obj.with_suffix('.d').write_text('unit.o: ' + dep)
                obj.write_bytes(header.read_bytes() if dep else b'other')
                return source, 0, '', []

            with patch.object(native.build, 'compile_one', compile_one):
                def build():
                    return [native.cached_object(path, [], [], {})[0] for path in (a, b)]
                original = build()
                self.assertEqual(build(), original)
                old = header.stat()
                header.write_bytes(b'new')
                os.utime(header, ns=(old.st_atime_ns, old.st_mtime_ns))
                changed = build()
                self.assertNotEqual(changed[0], original[0])
                self.assertEqual(changed[1], original[1])
                self.assertEqual(built, [a, b, a])
