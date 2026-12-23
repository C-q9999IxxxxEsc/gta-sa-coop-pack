"""Generated worlds in which the self-driving planner is known to fail (see docs/self-driving-tools.md).

An unexpected success means a bug is fixed: in test_self_driving.cpp, turn its Known("bug-...") into
Generate("property-..."), then remove it here.
"""
import unittest

from tools.gameplay_tests import native, properties

BUGS = {
    "bug-hill-scenery": "no-contact",
    "bug-moving-scenery": "no-contact",
    "bug-crossing-traffic": "no-contact",
    "bug-boxed-in": "gets-out",
    "bug-beside-the-route": "arrives",
}


class PlannerProperties(unittest.TestCase):
    def setUp(self):
        """Run here and only judge in the test: an expected failure would also hide a broken build."""
        suite = native.suites()["self_driving"]
        case = self._testMethodName.removeprefix("test_").replace("_", "-")
        self.failure = properties.execute(native.binary("self_driving", suite), case, 0, 128)
        if self.failure:
            self.assertEqual(self.failure["assertion"], BUGS[case], self.failure)


def known(self):
    self.assertIsNone(self.failure)


for bug in BUGS:
    setattr(PlannerProperties, "test_" + bug.replace("-", "_"), unittest.expectedFailure(lambda self: known(self)))
