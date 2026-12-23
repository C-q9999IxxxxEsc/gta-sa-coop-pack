"""Skipping tests in GitHub Actions is only right when exactly the same files passed before."""
import contextlib
import io
import os
import subprocess
import unittest
from unittest import mock

from tools import ci_tested


class CiTestedTest(unittest.TestCase):
    def ask(self, trees, passed, event="push", error=None):
        """trees: commit -> tree, the first one is checked out and the others are its parents."""
        head, *parents = trees

        def api(path):
            if error:
                raise error
            if path.startswith("commits/"):
                sha = path.removeprefix("commits/")
                return {"commit": {"tree": {"sha": trees[sha]}}, "parents": [{"sha": p} for p in parents if sha == head]}
            return {"workflow_runs": [{"html_url": "url"}] if any(f"head_sha={sha}&" in path for sha in passed) else []}

        out = io.StringIO()
        git = subprocess.CompletedProcess([], 0, stdout=head + "\n")
        with mock.patch.object(ci_tested, "api", api), mock.patch.object(subprocess, "run", return_value=git), \
                mock.patch.dict(os.environ, {"GITHUB_EVENT_NAME": event}), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
            ci_tested.main()
        return out.getvalue().strip()

    def test_merge_of_a_tested_up_to_date_branch(self):
        self.assertEqual(self.ask({"merge": "new", "main": "old", "branch": "new"}, {"branch"}), "tested=true")

    def test_release_tag_on_a_tested_commit(self):
        self.assertEqual(self.ask({"merge": "new"}, {"merge"}), "tested=true")

    def test_other_files_or_a_failed_run_are_tested(self):
        self.assertEqual(self.ask({"merge": "both", "main": "old", "branch": "new"}, {"main", "branch"}), "tested=false")
        self.assertEqual(self.ask({"merge": "new", "main": "old", "branch": "new"}, set()), "tested=false")

    def test_doubt_or_a_run_by_hand_means_testing(self):
        self.assertEqual(self.ask({"merge": "new"}, {"merge"}, event="workflow_dispatch"), "tested=false")
        for error in (subprocess.CalledProcessError(1, "gh"), KeyError("tree"), subprocess.TimeoutExpired("gh", 60)):
            self.assertEqual(self.ask({"merge": "new"}, {"merge"}, error=error), "tested=false")


if __name__ == "__main__":
    unittest.main()
