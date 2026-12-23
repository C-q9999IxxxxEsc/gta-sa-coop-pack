"""The check for helpers and experiment data that are no longer needed."""
import contextlib
import io
import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

from tools import doc_drift, leftovers


class LeftoversTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name) / "repo"
        self.root.mkdir()
        patcher = mock.patch.multiple(doc_drift, ROOT=self.root, MAIN="main")
        patcher.start()
        self.addCleanup(patcher.stop)
        self.git("init", "-q", "-b", "main")
        self.base = self.commit({"tools/run.py": "import helper\n", "tools/helper.py": "", "tools/lonely.py": "",
                                 "README.md": "Start run.\n", "modpack/version.json": '{"version": "2.0.0"}'})
        self.git("checkout", "-q", "-b", "work")

    def git(self, *args):
        return subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid", *args], cwd=self.root,
                              check=True, capture_output=True, text=True).stdout.strip()

    def write(self, files):
        for name, text in files.items():
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")

    def commit(self, files):
        self.write(files)
        self.git("add", "-A")
        self.git("commit", "-q", "-m", "x")
        return self.git("rev-parse", "HEAD")

    def run_main(self, *args, stdin=""):
        out = io.TextIOWrapper(io.BytesIO(), encoding="utf-8")
        with mock.patch.object(sys, "argv", ["x", *args]), mock.patch.object(sys, "stdin", io.StringIO(stdin)), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            code = leftovers.main()
        out.flush()
        return code, out.buffer.getvalue().decode("utf-8")

    def test_unchanged_branch_does_not_report_old_unused_helpers(self):
        self.assertEqual(self.run_main()[0], 0)
        self.write({"src/a.cpp": "int a;\n"})
        self.assertEqual(self.run_main()[0], 0)

    def test_new_helper_needs_a_mention(self):
        self.write({"tools/try_it.py": "", "modpack/tests/data/case.json": "{}", "modpack/tests/test_new.py": ""})
        code, out = self.run_main()
        self.assertEqual(code, 1)
        self.assertIn("tools/try_it.py: is new", out)
        self.assertIn("modpack/tests/data/case.json: is new", out)
        self.assertNotIn("test_new", out)
        self.write({"modpack/tests/test_new.py": 'open("case.json")\n', "README.md": "Start run or try_it.\n"})
        self.assertEqual(self.run_main()[0], 0)

    def test_helper_that_lost_its_last_user(self):
        self.write({"tools/run.py": "import helper_two\n"})
        code, out = self.run_main()
        self.assertEqual(code, 1)
        self.assertIn("tools/helper.py: is no longer mentioned", out)
        self.assertNotIn("lonely", out)

    def test_recordings_and_large_files(self):
        self.write({"docs/drive.ride": "x", "docs/big.txt": "x" * 2_000_001, "package/big.dat": "x" * 2_000_001})
        code, out = self.run_main()
        self.assertEqual(code, 1)
        self.assertIn("docs/drive.ride: looks like", out)
        self.assertIn("docs/big.txt: is 2.0 MB", out)
        self.assertNotIn("package/", out)

    def test_push_checks_the_whole_branch(self):
        first = self.commit({"tools/try_it.py": ""})
        head = self.commit({"README.md": "Start run now.\n"})
        code, out = self.run_main("--pre-push", stdin=f"refs/heads/work {head} refs/heads/work {first}\n")
        self.assertEqual(code, 1)
        self.assertIn("tools/try_it.py", out)
        code, _ = self.run_main("--pre-push", stdin=f"(delete) {'0' * 40} refs/heads/work {first}\n")
        self.assertEqual(code, 0)

    @unittest.skipUnless(sys.platform == "win32", "junctions")
    def test_linked_game_files_are_not_counted(self):
        self.write({"game/audio": "x" * 1000, "dist/try/own": "x"})
        subprocess.run(["cmd", "/c", "mklink", "/J", str(self.root / "dist/try/link"), str(self.root / "game")],
                       check=True, capture_output=True)
        self.assertEqual(leftovers.folder(self.root / "dist/try")[0], 1)

    def test_failed_git_is_not_a_pass(self):
        self.assertEqual(self.run_main("--base", "missing")[0], 2)

    def test_local_lists_old_data_and_deletes_nothing(self):
        self.commit({"README.md": "Output is in build/known.\n", ".gitignore": "/build/\n/dist/\n"})
        old, new = ["build/known/a", "build/trial/a", "dist/GTA-SA-Coop-Pack-1.0.0/a", "dist/GTA-SA-Coop-Pack-2.0.0/a",
                    "dist/try/instance/a"], ["build/fresh/a"]
        self.write(dict.fromkeys(old + new, "x"))
        for name in old:
            os.utime(self.root / name, (time.time() - 5 * 86400,) * 2)
        merged, dirty = self.root.parent / "merged", self.root.parent / "dirty"
        for path in (merged, dirty):
            self.git("worktree", "add", "-q", "--detach", str(path), "main")
        (dirty / "notes.txt").write_text("x", encoding="utf-8")
        code, out = self.run_main("--local")
        self.assertEqual(code, 0)
        for name in ("trial", "GTA-SA-Coop-Pack-1.0.0", "try"):
            self.assertIn(name, out)
        for name in ("known", "fresh", "GTA-SA-Coop-Pack-2.0.0", "dirty"):
            self.assertNotIn(name, out)
        self.assertIn(str(merged.name), self.run_main("--local", "--days", "0")[1])
        self.assertNotIn("dirty", self.run_main("--local", "--days", "0")[1])
        for name in old + new:
            self.assertTrue((self.root / name).exists())


if __name__ == "__main__":
    unittest.main()
