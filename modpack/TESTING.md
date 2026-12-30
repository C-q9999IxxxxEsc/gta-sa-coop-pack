# Release smoke checks

Record results for each release; this list is not a claim that gameplay was tested.

For self-driving, start with `python tools/test.py --driving`. The [short guide](../docs/driving-tests.md) covers setup, one-seed reruns and adding a check.

List live single-host scenarios with `python tools/test.py --list`. Run one with `python tools/test.py fair-police/bike-response --game`. See [setup, evidence and the known-failing comparison](../docs/gameplay-testing-roadmap.md#run-the-live-regression-milestone-1) or [add a case](../docs/gameplay-test-architecture.md#adding-a-case).

For the [warm edit loop](../docs/gameplay-testing-roadmap.md#fast-edit-and-rerun-loop), append `--keep-open` and use `python tools/test.py --rerun-last` after edits. Before release checks, run `python tools/test.py --close` and `python tools/build.py client` to close the test session and relink without the probe.

## Automated

For a quick [GTA-free check](../docs/gameplay-testing-roadmap.md#offline-dispatch-and-replay), use `python tools/test.py --native fair-police` or `python tools/test.py --replay modpack/tests/station-price.gfl`. `--native` runs every native suite; `--list-native` shows filters. See [adding a test suite](../docs/gameplay-test-architecture.md#adding-a-test-suite) to register a mod. The full suite below includes every standalone native test and the saved Fair Police (`.fpf`) and Gasoline (`.gfl`) regressions on Windows with llvm-mingw.

```powershell
python tools/fsd_check.py
python tools/i18n_check.py
python -m unittest discover -s modpack/tests -v
python tools/modpack.py verify
python tools/modpack.py build
```

Tests create disposable fixture directories and never touch the live game. Unittest discovery also runs the [seeded property and mutation checks](../docs/gameplay-testing-roadmap.md#generated-checks-and-failure-diagnosis). To inspect a counterexample, run `python tools/test.py --mutations` and use the printed one-seed rerun.

## Documentation drift

`python tools/doc_drift.py` asks GPT-6 Luna whether the Markdown files still match the code changes since `origin/main`, uncommitted files included. It uses the `opencode` CLI with a signed-in OpenAI subscription, so it runs on a developer's machine and not in GitHub Actions. `--base`, `--head` and `--model` change what is compared and by which model. Changes in `third_party` and `modpack/tests` are not checked.

`python tools/leftovers.py` finds helpers and experiment data that are no longer needed, without a model: new files in `tools/` or `modpack/tests/` that no other file mentions, helpers that lost their last mention on this branch, recordings, logs and backups, and new files over 2 MB. `--local` instead lists merged worktrees, experiment folders in `build/` and old packages and instances in `dist/` that have not changed for two days (`--days`). It never deletes anything.

To run both on every `git push`, leftovers first, turn the hook on once per clone:

```powershell
git config core.hooksPath .githooks
```

Leftovers or drift stop the push. So does an incomplete check, for example when the model cannot be reached or `opencode` is missing; the hook then prints `NOT CHECKED` with the reason. Only `git push --no-verify` pushes anyway. The docs check in the hook covers only the newly pushed commits, so after such a push run `python tools/doc_drift.py` by hand before the pull request.

## Two clients on one PC

Use the [paired regression](../docs/gameplay-testing-roadmap.md#4-reproduce-multiplayer-only-bugs) with `python tools/test.py fair-police/bike-response --coop`, then repeat with `--observer guest`. Verify the paired summary shows one owner assignment and mirror convergence in both directions. Use `--network cut` to check handling of delayed nominations. Relink `python tools/build.py client` after the live checks.

## Interactive, two PCs

- Extract the small ZIP outside the GTA folder (including a path with spaces) and launch without optional assets. Then import the v0.5.2 ZIP or extracted folder and confirm the extra mods appear. The staged `dist/GTA-SA-Coop-Pack-<version>/` already has all assets.
- Point **Base GTA Folder** at a supported GTA SA 1.0 US copy (clean or unclean) and click **Play GTA SA**; confirm the original GTA folder is untouched and the modpack version/commit appear in `instance\coop\coop.log`.
- Verify F9 hosting, invitation and joining with matching pack versions.
- Check menu mouse input (Esc/F9/Alt-Tab) and occupied-seat car entry (passenger redirect instead of carjacking).
- Visit clothing stores; buy and equip new items, leave the store, save and reload.
- Check `%TEMP%\ShoppingDatCompatibility.log` says loaded and protections restored, and `%TEMP%\DirectoryLimits.log` says APPLIED.
- Confirm borderless display at monitor resolution, Display Setup resolution switching, widescreen HUD and Framerate Vigilante with limiter on.
- Run a story mission together and save/load both players' progress.
- Toggle a mod off in `Play-Coop.cmd` and relaunch; confirm its `.asi` is removed and `coop.ini` is preserved.
- Click **Reset Instance** (or run `Reset-Instance.cmd`); verify `instance/` is removed while the original GTA folder, `local-mods/`, and saves remain untouched.
