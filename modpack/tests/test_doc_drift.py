"""The documentation drift check without its model: ranges, batches, answers and exit codes."""
import contextlib
import io
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from tools import doc_drift

ZERO = "0" * 40


def answer(*items):
    return json.dumps({"findings": [dict(zip(("doc", "quote", "code", "problem"), item)) for item in items]})


class DocDriftTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        patcher = mock.patch.multiple(doc_drift, ROOT=self.root, MAIN="main")
        patcher.start()
        self.addCleanup(patcher.stop)
        self.git("init", "-q", "-b", "main")
        self.base = self.commit(**{"a.md": "# A\nThe limit is 5.\n", "a.py": "LIMIT = 5\n"})
        self.git("checkout", "-q", "-b", "work")

    def git(self, *args):
        return subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid", *args], cwd=self.root,
                              check=True, capture_output=True, text=True).stdout.strip()

    def commit(self, **files):
        for name, text in files.items():
            (self.root / name).write_text(text, encoding="utf-8")
        self.git("add", "-A")
        self.git("commit", "-q", "-m", "x")
        return self.git("rev-parse", "HEAD")

    def run_main(self, *args, stdin="", **ask):
        out = io.TextIOWrapper(io.BytesIO(), encoding="utf-8")
        with mock.patch.object(doc_drift, "ask", **ask) as asked, mock.patch.object(sys, "argv", ["x", *args]), \
                mock.patch.object(sys, "stdin", io.StringIO(stdin)), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            code = doc_drift.main()
        out.flush()
        return code, out.buffer.getvalue().decode("utf-8"), asked

    def test_uncommitted_change_is_checked_and_located(self):
        (self.root / "a.py").write_text("LIMIT = 6\n", encoding="utf-8")
        (self.root / "new.py").write_text("NEW = 1\n", encoding="utf-8")
        code, out, asked = self.run_main(return_value=answer(("a.md", "limit is 5", "a.py:1", "It is 6."),
                                                             ("a.md", "limit is 7", "a.py:1", "Invented quote."),
                                                             ("../a.md", "limit is 5", "a.py:1", "No such document.")))
        self.assertEqual(code, 1)
        self.assertIn("a.md:2: limit is 5", out)
        self.assertIn("1 passage(s)", out)
        self.assertIn("+LIMIT = 6", asked.call_args.args[0])
        self.assertIn("+NEW = 1", asked.call_args.args[0])
        self.assertEqual(self.git("diff", "--cached", "--name-only"), "")

    def test_incomplete_check_stops_a_push(self):
        head = self.commit(**{"a.py": "LIMIT = 6\n"})
        for ask in ({"return_value": "Looks fine!"}, {"return_value": answer(("a.md", "limit is 7", "a.py:1", "It is 6."))},
                    {"side_effect": doc_drift.NotChecked("offline")}):
            code, out, _ = self.run_main("--head", head, **ask)
            self.assertEqual(code, 2)
            code, out, _ = self.run_main("--pre-push", stdin=f"refs/heads/work {head} refs/heads/work {ZERO}\n", **ask)
            self.assertEqual(code, 2)
            self.assertIn("NOT CHECKED", out)
            self.assertIn("PUSH STOPPED", out)
            self.assertNotIn("none found", out)

    def test_pushed_ranges(self):
        first = self.commit(**{"a.py": "LIMIT = 6\n"})
        head = self.commit(**{"a.py": "LIMIT = 7\n"})
        ranges = lambda remote, local=head: doc_drift.pushed_ranges([f"refs/heads/w {local} refs/heads/w {remote}"])
        self.assertEqual(ranges(ZERO), [(self.base, head)])
        self.assertEqual(ranges(first), [(first, head)])
        self.assertEqual(ranges("1" * 40), [(self.base, head)])  # rewritten: the remote commit is not known here
        self.assertEqual(ranges(first, ZERO), [])

    def test_checked_tree_cannot_configure_the_agent(self):
        (self.root / ".opencode" / "agents").mkdir(parents=True)
        tree = self.commit(**{"opencode.json": "{}", ".opencode/agents/doc-drift.md": "x", ".opencode/plugin.js": "x"})
        with tempfile.TemporaryDirectory() as temp:
            doc_drift.snapshot(tree, Path(temp))
            files = {p.relative_to(temp).as_posix() for p in Path(temp).rglob("*") if p.is_file()}
            self.assertEqual(files, {"a.md", "a.py", ".opencode/agents/doc-drift.md"})
            self.assertEqual((Path(temp) / ".opencode/agents/doc-drift.md").read_text(encoding="utf-8"), doc_drift.AGENT)

    def test_batches_keep_every_line(self):
        files = [f"diff --git a/{n} b/{n}\n" + "".join(f"+{n} {i}\n" for i in range(size))
                 for n, size in (("a", 5), ("b", 200), ("c", 5))]
        parts = doc_drift.batches("".join(files), 300)
        self.assertTrue(all(len(part) <= 300 for part in parts))
        for line in "".join(files).splitlines():
            self.assertTrue(any(line in part.splitlines() for part in parts))
        self.assertTrue(all(part.startswith("diff --git ") for part in parts))
        self.assertEqual(doc_drift.batches(""), [])


if __name__ == "__main__":
    unittest.main()
