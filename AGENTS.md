# GTA SA Co-op Pack

- Target classic GTA San Andreas 1.0 US on Windows. Verify native addresses and field offsets against that executable.
- Use gta-reversed as a reference for game logic and physics; confirm physics behavior and parameters against its source where possible, then validate runtime-specific or uncertain behavior with in-game measurements. Use `tools/re/` to trace the executable and compare findings.
- Core co-op code lives in `src/client`, `src/server`, and `src/common`. Optional gameplay mods live in `modpack/mods/`.
- Run `python tools/build.py client` for client changes or `python tools/build.py` for all targets. Close GTA and the co-op server before running `python -m unittest discover -s modpack/tests`.
- Treat live gameplay tests (`tools/test.py --game`, `--coop`) as the final check, not a development loop. Iterate with `python tools/test.py --changed`, replays and simulation. Then run one live batch for the affected behavior, at most 5 minutes in one game session. After a live failure, reproduce it offline before launching the game again. Compare builds in replay or simulation, not by repeated live runs. Ask before exceeding this.
- Pick the test command by what you changed. None of these start GTA:
  - Any mod or client logic: `python tools/test.py --changed`. One suite: `--native <suite>`.
  - Self-driving planner: `python tools/test.py --driving`, then `--survey gauntlet --trials 500` before and after to compare failures in harder worlds. The [testing guide](docs/driving-tests.md) covers single seeds and adding a check.
  - Python tools: `python -m unittest modpack.tests.<module>`.
- While editing, run only the affected test modules. Run the full Python suite once, before merging.
- When two fixes for the same symptom have not held, don't write a third patch. Explain what each assumed and which design choice allows the symptom, compare two or three alternative designs, recommend one with a cheap offline experiment, and ask the user. Another mode, latch, timer or special case counts as a patch.
- Never leave work only on this PC. Commit and push your own feature branch after each milestone and before you stop, even if the work is unfinished or failed; start the subject with `wip:` and say what doesn't work. Use `git push --no-verify -u origin HEAD`: the docs and leftovers checks run later, before the pull request. Pushing a feature branch doesn't start GitHub Actions, but opening a pull request, pushing to a branch that has one, or pushing `main` or a tag does, so do those only when the user asks. The repository is public: never push secrets, personal data or large recordings. Don't force-push.
- Remove one-off helpers and experiment data once their result is written down. Run `python tools/leftovers.py` before you finish a task, and both it and `python tools/doc_drift.py` before a pull request. `python tools/leftovers.py --local` lists old worktrees and experiment folders on this PC; delete only your own, and ask about the rest.
- Treat `build/` and `dist/` as generated output. Test in a managed instance and keep the original GTA installation untouched.
- Implement larger features on a separate branch and git worktree, and leave a runnable managed test instance under `dist/` (via `python tools/modpack.py create-instance --base ... --out dist/<name>/instance --enable <mod>`) with the feature built and enabled for manual testing.
- For NPC behavior, trace assignment, interruption, completion and [return to ambient tasks](docs/troubleshooting.md#npcs-standing-still-after-a-scripted-task-10-us). When porting CLEO scripts, identify what their cleanup restores before replacing or omitting it.

## Where to look first

- For gameplay bugs, follow the [troubleshooting guide](docs/troubleshooting.md). Search `docs/` for the symptom, task ID, or native address before repeating an investigation.
- For launch, networking, entity ownership, and source locations, see [co-op architecture](docs/coop-architecture.md).
- For live repro commands and prior runs, see the [gameplay testing roadmap](docs/gameplay-testing-roadmap.md). For NPC task timelines and test diagrams, see [gameplay test architecture](docs/gameplay-test-architecture.md).
- For Fair Police behavior, CLEO findings, and dispatch decisions, see the [implementation spec](docs/fair-police.md). For Gasoline Mod, see [gasoline-mod.md](docs/gasoline-mod.md).
- To test self-driving without GTA, see the [testing guide](docs/driving-tests.md). Known planner failures are in [harder worlds](results/gauntlet.md) and [regression seeds](results/driving-tests.md#known-planner-failures).
- For Lively Peds, its paired test and every native address it uses, see [lively-peds.md](docs/lively-peds.md).
- For the self-driving mod, see [settings and controls](docs/self-driving.md), the [planner](docs/self-driving-planner.md), [recording and simulation tools](docs/self-driving-tools.md) and the [vehicle model](docs/self-driving-physics.md).
- For mod development, deployment, and hot reload, see the [maintainer guide](modpack/README.md). For release checks, see [modpack testing](modpack/TESTING.md).
