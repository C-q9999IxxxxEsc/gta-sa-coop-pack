---
name: release-pack
description: Commit pending work, merge it to main and publish a new GTA SA Co-op Pack release (pack-v* tag) on GitHub. Use whenever the user asks to release, ship, publish or tag the modpack, cut a new version, or merge a feature branch to main and release it, even if they only mention one of those steps.
---

# Release the GTA SA Co-op Pack

Pushing a `pack-v<version>` tag makes `.github/workflows/modpack-release.yml` build and publish the
update ZIP. Players' launchers offer it straight away, so finish every check before pushing the tag.

If the user asked for only part of this (for example, just the merge), stop after that part.

## 1. Look before changing anything

```powershell
$r = 'C-q9999IxxxxEsc/gta-sa-coop-pack'
git fetch --all --tags
git status -sb
git worktree list
git rev-list --left-right --count origin/main...HEAD
gh release list -R $r --limit 5
gh api "repos/$r/rules/branches/main"
Get-Content modpack/version.json
```

- Pass `-R $r` to every `gh` command. Without it, `gh` uses the `upstream` repository. Its `v0.3.x`
  tags are not pack releases.
- Read the whole diff, untracked files included. Leave out secrets, recordings and generated files
  (`build/`, `dist/`).
- Release only the current worktree. Report uncommitted changes in other worktrees, including the
  `main` checkout, but don't commit, stash or discard them.
- If `origin/main` has commits the branch lacks, merge it into the branch before testing.

## 2. Run the unit tests

```powershell
python tools/fsd_check.py
python tools/i18n_check.py
python tools/build.py
python tools/test.py --native
```

Stop on a failure and report it.

Don't run the full suite (`python -m unittest discover -s modpack/tests`) or live game tests locally:
the user finds them too slow for a release. GitHub Actions runs the full suite on the pull request.
The runs on `main` and before publishing skip it when exactly the same files already passed (`tools/ci_tested.py`),
so bring the branch up to date with `main` before opening the pull request. If Python tools or the launcher changed, that run is the
first to test them.

Don't hold the release for the gameplay smoke checks in `modpack/TESTING.md`. State in the final
report that gameplay wasn't tested, unless the user says it was.

## 3. Commit and set the version

1. Split the work into logical commits, using the `type(scope): summary` style from `git log`.
2. Raise the third number by default, even for new features (`0.9.0` -> `0.9.1`). Raise the first or
   second number only when the user explicitly says this release is bigger. Check that the `pack-v`
   tag is unused.
3. Change `version` in `modpack/version.json`. Leave `dependencyRelease` alone unless the pinned
   dependencies changed. Commit as `chore(release): prepare pack v<version> with <highlights>`.
4. Check the package:

```powershell
python tools/modpack.py verify
python tools/modpack.py build --repository $r
```

## 4. Merge to main through a pull request

`main` requires a pull request, one approval and a passing `build` check. The owner's account can
bypass this, so a direct `git push origin HEAD:main` succeeds and skips the rules. Don't do that.

```powershell
git push origin HEAD
gh pr create -R $r --base main --head <branch> --title "<title>" --body-file <file>
gh pr checks <number> -R $r --watch
```

The pre-push hook runs `tools/doc_drift.py`, which compares the docs with the code. Check each
finding against the code, fix the docs, commit and push again. Don't use `--no-verify` unless the
user agrees. To see what the whole branch will report, run `python tools/doc_drift.py` before pushing.

When `build` passes, give the user the PR link. GitHub doesn't let authors approve their own PRs, so
ask the user to have someone approve it or to explicitly allow a bypass for this PR. Then run:

```powershell
gh pr merge <number> -R $r --merge            # approved
gh pr merge <number> -R $r --merge --admin    # only if the user allowed the bypass
```

## 5. Tag the commit on main

Wait for the `build` run on the new `main` commit, then tag that exact commit:

```powershell
git fetch origin
$sha = git rev-parse origin/main
$id = gh run list -R $r --commit $sha --workflow build.yml --limit 1 --json databaseId --jq '.[0].databaseId'
gh run watch $id -R $r --exit-status
git show "${sha}:modpack/version.json"        # must match the tag
git tag -a pack-v<version> $sha -m "GTA SA Co-op Pack <version>: <highlights>"
git push origin refs/tags/pack-v<version>
```

If `$id` is empty, the run hasn't started yet; look it up again. Push only this tag, not `--tags`.

## 6. Check the release and write its notes

```powershell
$id = gh run list -R $r --workflow modpack-release.yml --branch pack-v<version> --limit 1 --json databaseId --jq '.[0].databaseId'
gh run watch $id -R $r --exit-status
gh release view pack-v<version> -R $r
```

- If the workflow fails, read its log with `gh run view $id -R $r --log-failed`. Rerun a temporary
  failure. If the code needs a fix, release it under a new patch version. Don't move or delete a
  pushed tag without asking.
- Confirm that the release has `GTA-SA-Coop-Update-<version>.zip` and its `.sha256`, is not a draft and
  is marked Latest. Download both files to a new temporary folder and compare the hash.
- The workflow writes only install instructions and a changelog link. Add two to four short,
  player-facing highlights above them, based on the commits since the last pack tag. Save the current
  body to a file, add the highlights at the top and run
  `gh release edit pack-v<version> -R $r --notes-file <file>`.

## 7. Report

Give the release link, version, `main` commit and test results. Also list anything skipped or
bypassed, uncommitted work in other worktrees, and whether the local `main` checkout is behind
`origin/main`. Update that checkout with `git merge --ff-only origin/main` only if it is clean.
