#!/usr/bin/env python3
"""
Tells GitHub Actions whether exactly these files already passed the build workflow (python tools/ci_tested.py).

A merge commit whose files equal those of the merged branch needs no second test run, and a release tag on it no third.
Compares the git tree of the checked-out commit with that commit and its parents, and looks for a successful run of
build.yml on one with the same tree. Prints tested=true or tested=false for $GITHUB_OUTPUT. When in doubt it is false.
"""
import json
import os
import subprocess
import sys


def api(path):
    out = subprocess.run(["gh", "api", f"repos/{os.environ['GITHUB_REPOSITORY']}/{path}"], check=True,
                         stdout=subprocess.PIPE, timeout=60).stdout
    return json.loads(out)


def tested_by(sha):
    """The URL of a successful build of the same files as in this commit, or None."""
    commit = api(f"commits/{sha}")
    tree = commit["commit"]["tree"]["sha"]
    for candidate in [sha, *(parent["sha"] for parent in commit["parents"])]:
        if candidate != sha and api(f"commits/{candidate}")["commit"]["tree"]["sha"] != tree:
            continue
        runs = api(f"actions/workflows/build.yml/runs?head_sha={candidate}&status=success&per_page=1")["workflow_runs"]
        if runs:
            return runs[0]["html_url"]
    return None


def main():
    url = None
    if os.environ.get("GITHUB_EVENT_NAME") != "workflow_dispatch":  # started by hand: always test
        try:
            url = tested_by(subprocess.run(["git", "rev-parse", "HEAD"], check=True, stdout=subprocess.PIPE,
                                           text=True).stdout.strip())
        except (OSError, subprocess.SubprocessError, ValueError, KeyError, TypeError) as error:
            print(f"could not look for an earlier run: {error}", file=sys.stderr)
    print(f"the same files passed in {url}" if url else "no earlier run of these files, testing", file=sys.stderr)
    print(f"tested={'true' if url else 'false'}")


if __name__ == "__main__":
    main()
