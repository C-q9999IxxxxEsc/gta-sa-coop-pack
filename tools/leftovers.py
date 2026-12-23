#!/usr/bin/env python3
"""
Finds helpers and experiment data that are no longer needed (python tools/leftovers.py). It never deletes anything.

By default it checks what the current branch, uncommitted files included, changes since it left origin/main:
- new helper scripts and test data that no other file mentions,
- existing ones whose last mention the branch removed,
- new recordings, logs, dumps and backups, and new files over 2 MB outside package/.
The pre-push hook (.githooks/pre-push) runs the same check. Exit code 0: clean, 1: leftovers, 2: not checked.

--local lists what is left on this PC instead: merged worktrees, experiment folders in build/ and old packages and
instances in dist/ of this checkout. It always exits with 0.
"""
import argparse
import fnmatch
import json
import os
import subprocess
import sys
import time
from pathlib import Path

try:
    from tools import doc_drift
except ImportError:  # started as a script
    import doc_drift

ROOT = Path(__file__).resolve().parent.parent
MAX_BYTES = 2_000_000
# Where a file is only worth keeping if something mentions it
HELPERS = ("tools/*", "modpack/tests/*")
# Found by their place or started by hand
ENTRY_POINTS = ("modpack/tests/test_*", "tools/gameplay_tests/probe/cases/*", "tools/re/*", "*/__init__.py", "*.md")
DEBRIS = ("*.ride", "*.log", "*.dmp", "*.jsonl", "*.bak", "*.orig", "*.rej", "*.tmp", "*.pyc", "*.pdb", "*.blg", "*.etl")
VENDORED = ("package/*", "third_party/*", "*/third_party/*")


def matches(path, patterns):
    return any(fnmatch.fnmatchcase(path, pattern) for pattern in patterns)


def unmentioned(paths, tree):
    """Those of the paths whose file name, without its extension, is a whole word in no other file of the tree."""
    if not paths:
        return []
    names = "\n".join(sorted({Path(path).stem for path in paths})) + "\n"
    result = subprocess.run(["git", "-c", "core.quotepath=false", "grep", "-IowFz", "-f", "-", tree], cwd=doc_drift.ROOT,
                            input=names.encode(), stdout=subprocess.PIPE)
    if result.returncode > 1:
        raise subprocess.CalledProcessError(result.returncode, result.args)
    users = {}
    for line in result.stdout.decode("utf-8", "replace").splitlines():
        file, _, name = line.partition("\0")
        users.setdefault(name, set()).add(file.split(":", 1)[1])
    return [path for path in paths if not users.get(Path(path).stem, set()) - {path}]


def branch_leftovers(base, tree):
    """(path, reason) of every leftover that the changes from base to tree add or cause."""
    git = doc_drift.git
    added = [p for p in git("diff", "--name-only", "--no-renames", "--diff-filter=A", "-z", base, tree).split("\0") if p]
    if not git("diff", "--name-only", base, tree).strip():
        return []
    sizes, helpers = {}, []
    for entry in git("ls-tree", "-r", "-l", "-z", tree).split("\0"):
        if entry:
            info, path = entry.split("\t", 1)
            size = info.split()[3]
            sizes[path] = int(size) if size.isdigit() else 0
            if matches(path, HELPERS) and not matches(path, ENTRY_POINTS):
                helpers.append(path)
    found = {}
    for path in added:
        if matches(path, VENDORED):
            continue
        if matches(path, DEBRIS):
            found[path] = "looks like a recording, log or backup"
        elif sizes[path] > MAX_BYTES:
            found[path] = f"is {sizes[path] / 1e6:.1f} MB"
    unused = [path for path in unmentioned(helpers, tree) if path not in found]
    old = [path for path in unused if path not in added]
    found.update((path, "is new, but no other file mentions it") for path in unused if path in added)
    found.update((path, "is no longer mentioned by any other file") for path in set(old) - set(unmentioned(old, base)))
    return sorted(found.items())


def folder(path):
    """(bytes, days since the newest file changed) of a folder or file, without following links inside it."""
    total, newest = 0, 0.0
    files = [path] if path.is_file() else []
    for top, folders, names in ([] if path.is_file() else os.walk(path)):
        # os.walk goes into junctions, and test instances have some to the original game
        folders[:] = [name for name in folders if not os.path.isjunction(os.path.join(top, name))]
        files += [Path(top) / name for name in names]
    for file in files:
        try:
            stat = file.lstat()
        except OSError:
            continue
        total, newest = total + stat.st_size, max(newest, stat.st_mtime)
    return total, (time.time() - (newest or path.stat().st_mtime)) / 86400


def worktrees():
    """Merged worktrees without uncommitted files, except the main checkout and this one."""
    paths = [line[9:] for line in doc_drift.git("worktree", "list", "--porcelain").splitlines()
             if line.startswith("worktree ")]
    for path in map(Path, paths[1:]):
        if not path.is_dir() or path.resolve() == doc_drift.ROOT.resolve():
            continue
        run = lambda *args: subprocess.run(["git", *args], cwd=path, capture_output=True, text=True)
        head = run("rev-parse", "HEAD").stdout.strip()
        status = run("status", "--porcelain")
        if head and status.returncode == 0 and not status.stdout.strip() and \
                doc_drift.git_ok("merge-base", "--is-ancestor", head, doc_drift.MAIN):
            yield path, f"worktree, merged into {doc_drift.MAIN}, nothing uncommitted"


def local_leftovers(days):
    """(path, reason, bytes, age in days) of what is probably no longer needed on this PC, largest first."""
    root = doc_drift.ROOT
    candidates = list(worktrees())
    for path in sorted((root / "build").glob("*")):
        if path.is_dir() and not doc_drift.git_ok("grep", "-qF", "-e", f"build/{path.name}"):
            candidates.append((path, "no tool or document mentions this folder"))
    version = json.loads((root / "modpack/version.json").read_text(encoding="utf-8"))["version"]
    for path in sorted((root / "dist").glob("*")):
        if path.name.startswith("GTA-SA-Coop-") and version not in path.name:
            candidates.append((path, f"package of another version than {version}"))
        elif path.is_dir() and not path.name.startswith("GTA-SA-Coop-"):
            candidates.append((path, "test instance or experiment"))
    rows = [(path, reason, *folder(path)) for path, reason in candidates]
    return sorted((row for row in rows if row[3] >= days), key=lambda row: -row[2])


def main():
    parser = argparse.ArgumentParser(description="Find helpers and experiment data that are no longer needed.")
    parser.add_argument("--base", help=f"compare with this commit (default: where the branch left {doc_drift.MAIN})")
    parser.add_argument("--pre-push", action="store_true", help="read the pushed refs from stdin, as a git hook")
    parser.add_argument("--local", action="store_true", help="list leftovers on this PC instead")
    parser.add_argument("--days", type=float, default=2, help="with --local: unchanged for this long (default: 2)")
    args = parser.parse_args()
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(encoding="utf-8", errors="replace")
    try:
        if args.local:
            rows = local_leftovers(args.days)
            for path, reason, size, age in rows:
                print(f"{size / 1e9:6.2f} GB  {age:4.0f} days  {path}\n{'':22}{reason}")
            print(f"leftovers: {len(rows)} on this PC, {sum(row[2] for row in rows) / 1e9:.1f} GB. "
                  "Check that nobody uses them before deleting.")
            return 0
        if args.pre_push:
            heads = [head for _, head in doc_drift.pushed_ranges(sys.stdin.read().splitlines())]
        else:
            heads = [doc_drift.working_tree()]
        found = {}
        for head in heads:
            # The whole branch, not only the new commits: earlier pushes may have skipped the hook
            base = args.base or doc_drift.git("merge-base", doc_drift.MAIN, head if args.pre_push else "HEAD").strip()
            found.update(branch_leftovers(base, head))
    except (subprocess.CalledProcessError, OSError) as error:
        print(f"leftovers: NOT CHECKED, {error}", file=sys.stderr)
        return 2
    for path, reason in sorted(found.items()):
        print(f"{path}: {reason}")
    if found:
        print(f"leftovers: {len(found)} file(s). Remove them, or mention a helper where it is used or documented."
              + (" If they are right, push with --no-verify." if args.pre_push else ""))
        return 1
    print("leftovers: none found")
    return 0


if __name__ == "__main__":
    sys.exit(main())
