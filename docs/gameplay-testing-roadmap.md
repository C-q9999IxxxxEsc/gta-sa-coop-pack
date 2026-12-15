# Roadmap: reproduce a free-roam bug and rerun it fast

The goal is to go from a bug report to one repeatable command, then edit, rerun and see the first place behavior diverges.

See the [Mermaid diagrams for the framework, NPC ownership and driver response](gameplay-test-architecture.md) and [how to add a case](gameplay-test-architecture.md#adding-a-case).

## Run the live regression (milestone 1)

From the repo root on Windows, use Python 3.11+ with `pywin32`, the repo's llvm-mingw toolchain, a managed classic 1.0 US instance and a local free-roam save. The defaults look for exactly one `dist/*/instance/instance.json` and slot 1 in Documents. Override with `--instance "...\instance" --save "...\GTASAsf2.b"`. The selected save is copied to slot 1 in a private profile.

```powershell
# Discover cases without compiling or launching GTA
python tools/test.py --list

# Current client, server and Fair Police
python tools/test.py fair-police/bike-response --game
python tools/test.py fair-police/car-response --game

# Core co-op check, no gameplay mod deployed
python tools/test.py ambient/civilian-snapshot --game

# Known failure: use the original 0.5.5 payload (9888194), not a mutable instance/scripts copy
python tools/test.py fair-police/bike-response --game --fair-police-asi dist/GTA-SA-Coop-Pack-0.5.5/payload/scripts/FairPolice.asi
```

The [runner](../tools/test.py) builds incrementally and [launches](../tools/gameplay_tests/host.py) the disposable copy's `Play-Modpack.cmd` with a private local server. The [runtime](../tools/gameplay_tests/probe/Scenario.cpp) selects one case. The [Fair Police fixture](../tools/gameplay_tests/probe/PoliceResponse.cpp) moves the player to Grove Street, spawns an ambient civilian and native driver, and changes **one damage sample** for the player in Fair Police's enumeration. This tests live selection, assignment, exit and patrol, not native damage detection. Seed 0 denotes the fixed layout. The fixture temporarily sets pedestrian and traffic density to zero; GTA's RNG isn't seeded. A competing patrol invalidates the setup.

Only `PASS` returns zero for a run. Read `build/test-runs/<run-id>/summary.json` for the first failed step, binary and save hashes, timing and rerun command. Compare `timeline.jsonl` around `synthetic damage` with `FairPolice.log` and `coop.log`; `failure.bmp` is best effort. Seat −1 is driver, −2 is outside the fixture vehicle. `FAIL` means a gameplay assertion failed; `SETUP_ERROR` means the fixture, launch or evidence was invalid. `TIMEOUT` is a process deadline (`--timeout` in seconds for GTA); `CRASH` means the game exited unexpectedly. The default cold run discards its private process tree, save copy and sandbox.

`--with` links the probe into the normal build output. Run `python tools/build.py client` before using `build/release/bin/coop.dll` outside this test.

## Fast edit and rerun loop

```powershell
python tools/test.py fair-police/bike-response --game --keep-open
# Edit the mod, then rebuild and rerun the previous case once:
python tools/test.py --rerun-last
# Switch cases, or run the same case ten times:
python tools/test.py fair-police/car-response --game --keep-open
python tools/test.py fair-police/bike-response --game --repeat 10 --keep-open
python tools/test.py --close
```

- `--keep-open` keeps one managed job per checkout until `--close` or 15 minutes idle. `--rerun-last` remembers the case, instance, save, binary override and keep-open preference. Select an explicit case without `--fair-police-asi` to return to building the current mod.
- `--repeat N` builds once, stops at the first non-pass and writes a new evidence directory per iteration. Without `--keep-open`, the session closes after the batch. Close the session before running the full release checks.
- A new client (including probe changes), server, reload host, save, game, loader, launcher or plugin selection requires a new process. A changed Fair Police binary reloads in place. The same mod also reloads between unchanged runs to clear its state. The [warm lifecycle](gameplay-test-architecture.md#warm-reruns) shows when the request can start.
- Compare `game_pid`, `generation`, `shadow`, `sha256` and `reused` in the summaries. `DevHotReload.log` and `FairPolice.log` contain this iteration's new lines. A failed reload is a setup error. A failed reset, crash, timeout or invalid evidence closes the session.

## Offline dispatch and replay

Use the Windows llvm-mingw toolchain from `tools/get-toolchain.ps1`. These commands need no game files, instance, save, running server or ASI.

```powershell
python tools/test.py --list-native
python tools/test.py --native delayed-nomination
python tools/test.py --native
python tools/test.py --changed
python tools/test.py --replay modpack/tests/bike-055.fpf
python tools/test.py --replay modpack/tests/car-retirement.fpf
```

`--native` runs all 16 named dispatch and relay cases or filters by substring. Zero matches is an error. `--changed` selects native suites by paths changed since HEAD, including staged and untracked files. [native.py](../tools/gameplay_tests/native.py) caches assertion-enabled executables under `build/gameplay-tests/`, checking compiler stamps, flags and hashes of the sources and transitive project headers from compiler depfiles.

Each live driver run produces `dispatch.fpf` beside `timeline.jsonl`. Pass the run directory or the file to `--replay`. To compare the original seated-officer bug in a source checkout with history:

```powershell
# Write a comparison source under build/, leaving the working tree's dispatch.cpp in place.
New-Item -ItemType Directory -Force build | Out-Null
git show 9888194:modpack/mods/fair-police/dispatch.cpp | Set-Content -Encoding utf8 build/dispatch-055.cpp
python tools/test.py --replay modpack/tests/bike-055.fpf --dispatch-source build/dispatch-055.cpp
# For a new live failure, replace RUN_ID with the directory name printed by --game.
python tools/test.py --replay build/test-runs/RUN_ID --dispatch-source build/dispatch-055.cpp --shrink build/reduced.fpf
python tools/test.py --replay build/reduced.fpf
```

The comparison uses compatible current headers and `coop_sync.cpp`. The two commands using the old source should **exit 1** for the bike selection failure. `--shrink` only writes a new file on decision failure. It removes chunks of ticks, replaying each candidate with a fresh dispatch and retaining the same failure and entities. A passing replay exits 0; missing inputs, truncation or a malformed capture exit 2. Add a reduced `.fpf` to `modpack/tests/` once the fixed code passes it; unittest discovery runs the saved files in CI.

See the [recorder and replay diagram](gameplay-test-architecture.md#from-a-live-incident-to-offline-replay). The recorder runs during a driver fixture. It retains up to 30 seconds or 4096 ticks plus pinned markers within that count. Press F8 during the case for `snapshot.fpf`; cleanup writes `dispatch.fpf` on success or failure. `summary.json` records its tick count, truncation flag and SHA-256. A snapshot before damage is diagnostic only. This is a local-driver decision test: `PASS selection` checks the assignment request; `PASS selection + retirement` also checks the release decision. Verify actual motion and task restoration in GTA.

## Other checks

Run from the repo root on Windows. Read [AGENTS.md](../AGENTS.md) and [troubleshooting](troubleshooting.md) first.

```powershell
# Focused dispatch and relay test, no GTA required
python -m unittest discover -s modpack/tests -p test_fair_police.py -v

# Incremental builds: use the target you changed
python tools/build.py fair_police
python tools/build.py client
```

The [C++ tests](../modpack/tests/test_fair_police.cpp) drive dispatch with synthetic snapshots and a controllable clock. The [Python wrapper](../modpack/tests/test_fair_police.py) also runs the captured regressions. Check for skipped tests if the compiler is missing.

## First scenario: `fair-police/bike-response`

**Why this one:** v0.5.5 (`9888194`) excluded seated officers. With an eligible bike patrol as the only candidate, it should report `no officer`. v0.5.6 should dispatch once, dismount and walk away afterward. This gives us a known failure and a known fix for validating the harness itself.

1. **Arrange.** Load a copied free-roam save in a managed instance. Wait for a ready player, no mission, scene, menu or wanted level, streamed ground and a stable rider. Confirm the rider, suspect and victim are in the same area, in range and eligible. Reject a contaminated setup if a different officer could win. Let dispatch sample its initial baseline.
2. **Trigger.** Produce one fresh qualifying incident. For the first version a synthetic damage sample is sufficient; label it as such. Exercise the real observer, selection and assignment paths. Don't call `assign` directly or count this as validation of GTA's damage detection.
3. **Observe.** Require the intended officer and target, one assignment, the matching root task and a completed dismount. Record transitions each game tick so a short-lived subtask isn't missed. Wait for conditions with deadlines, not a series of fixed sleeps.
4. **Finish.** End the incident after dismount. Check that the response releases the officer and they actually move on patrol after temporary tasks finish. A successful script command, a log message or an empty task slot alone is insufficient.
5. **Reset.** Remove only scenario-owned entities, restore changed state and verify no leftover assignments or cooldowns affect the next run. On a failed reset, reload the disposable save or restart the test instance. Keep the failed trace.

Use the [observed task sequences](troubleshooting.md#when-the-npc-starts-in-a-vehicle). Driver/rider slots 3/4 normally go `711/709 → 1000/709 → 1000/912 → empty/912`. Exit `704` is a child of `1000`. An empty slot 3 above `912` is healthy; above `203` a displaced foot patrol can be stuck. Check all five slots, not just `ActivePrimaryTaskType`.

## Implementation order

### 1. One command, one local host, one trustworthy result — implemented

Command: `python tools/test.py fair-police/bike-response --game`. Start with a single local host, no guest. Keep the scenario separate from process management so adding a car variant doesn't require another launcher.

- Use Python for setup, building, launching, deadlines and reporting. Keep the test-only `coop::Module` **outside** `src/client` (its `.cpp` files are auto-discovered). Compile it via `python tools/build.py client --with tools/gameplay_tests/probe`. Use [Core.h](../src/client/shared/lib/core/Core.h) callbacks for all GTA reads and actions on the game thread.
- Start with a fixed scenario ID and per-run request/result files in the sandbox. Use unique run IDs, atomic writes and a process timeout. No general remote command interface needed.
- Save `summary.json`, `timeline.jsonl` and the run's log excerpts under `build/test-runs/<run-id>/`. Print the failing step, expected vs. actual, elapsed time, artifact path and exact rerun command. Distinguish `PASS`, `FAIL`, `SETUP_ERROR`, `TIMEOUT` and `CRASH`; only a verified pass exits zero.
- Include build and binary identity, trigger type, seed, world generation, game time, elapsed time, owner/net ID, handle, seat, speed, task slots, child, target and dispatch outcome. Record changes rather than dumping identical frames. Capture a screenshot on failure when possible via `core::RequestScreenshot`.

**Done when:** one command reproduces the old selection failure and passes on the fixed build with equivalent fixtures. Use separate worktrees or isolated binaries for comparison. Missing saves, stale results and failed launches must not look like gameplay failures.

### 1.5. Reusable gameplay testing framework — implemented

- Discover [case files](../tools/gameplay_tests/probe/cases) with `--list`. Run any selected case through the same game-thread runtime, step deadlines, assertions, timeline and cleanup.
- Share [world, player, NPC and vehicle fixtures](../tools/gameplay_tests/probe/Fixtures.h). Keep the Fair Police observer and assignment hooks in its own suite. The bike and car scenarios both test a single eligible driver. The car fixture removes any passenger created by GTA's randomized occupant setup before taking the baseline.
- Verify run and case identity, completion and reset centrally. Check the actual vehicle model, dispatch log, task sequence and uninterrupted movement separately for Fair Police.

**Done when:** a developer can add a short test without changing the launcher or runtime. [Civilian snapshot](../tools/gameplay_tests/probe/cases/ambient/civilian-snapshot.cpp) is a standalone example using only the co-op ambient API and framework.

### 2. Keep GTA warm across edits — implemented

Use the [fast edit and rerun loop](#fast-edit-and-rerun-loop). Reuse the ready game and probe, reset the scenario, and rerun only the affected case.

- For mod-only changes, reuse [DevHotReload](../modpack/hot-reload/hot_reload_api.h) and [tools/dev.py](../tools/dev.py). Wait for a successful load of the expected generation on each client before triggering. A copied DLL alone doesn't prove it's running. Never load a static and hot-reloaded copy together.
- For changes to `coop.asi`, the probe or the reload host, restart the affected test processes. `--with` writes the normal `coop.dll` output; copy that exact binary into the sandbox before a normal build relinks it. `dev.py deploy --target client` builds again **without** the probe. Verify a normal build excludes the probe before packaging.
- Measure build, deploy, startup, scenario and reset separately. Compare cold and warm runs. Aim for under two seconds of warm runner overhead excluding compile time and actual gameplay; measure before optimizing.

**Done when:** ten consecutive runs use one GTA process with fresh evidence each time. A mod edit changes the loaded generation. A failed reload never tests the previous binary as if it were the new one.

### 3. Turn a live failure into a fast regression test - implemented

- The [offline loop](#offline-dispatch-and-replay) adapts the rolling recorder and reduction approach from [Co-op Anything’s Flight](https://github.com/cranebeaker/coop-anything/tree/main/tools/flight). [FPFLT001](../tools/gameplay_tests/Flight.h) stores the ordered pool, frame clocks, damage sample, lookup, sight, task and streaming answers, tokens and incoming FPOL nominations. The format is local to this repo.
- Replay calls the real `Dispatch::Receive` and `Tick`. The local-driver checks require no outgoing nomination, exactly one assignment to the intended pair and, when death is observed, a `ResumePatrol` retirement. The fixture pins baseline, trigger and incident end. A saved log or verdict cannot satisfy these checks.
- Named cases cover driver exit, moving versus stopped passenger eligibility, interrupted exit, disappearing suspects and foot patrol retirement. The live evidence verifier rejects an empty script slot above a stuck patrol. [Native suite discovery](../modpack/tests/test_native.py) also covers directory limits, hot reload, ped robbery and pigeons.

**Done when:** a saved decision failure can be reproduced without launching GTA, and the same fix can be checked in-game. Target a warm focused test under two seconds.

### 4. Reproduce multiplayer-only bugs

Proposed: `python tools/test.py fair-police/bike-response --coop`. Launch a second isolated client. Wait for both players and the matching network entities, then trigger on the victim owner. Assert one nomination, exactly one assignment on the officer owner, and visible exit and recovery on the mirror. Swap roles. Correlate by run ID, sequence and network identity, never local handles or absolute timestamps across clients.

1. **Establish a direct baseline.** In all ten milestone 2 solo runs both officer and suspect had `net_id=0` at the trigger. In the normal cross-owner case require both NPCs to resolve on both clients before triggering. Zero denotes the sending player only in the [victim field](fair-police.md#cross-owner-nomination). Test late announcements separately.
2. **Find the first disagreement.** Align host/guest traces by `(run_id, sender, sequence)` and entity `(owner, net_id)` within an ownership interval. Record handoffs explicitly, including any new ID. Follow nomination → receipt → owner decision → assignment → exit → mirror convergence. Keep all five task slots for diagnosis, but [mirrors use their own tasks](../src/client/entities/ped/Peds.cpp): compare seat, on-foot state and movement within a declared tolerance and time window. Report the first missing or conflicting milestone and links to both traces in `summary.json`.
3. **Add controlled network faults.** Evaluate [Chaos](https://github.com/cranebeaker/coop-anything/tree/main/tools/chaos) on loopback between the guest and server only. Keep the host direct. Start clean, wait for the fixture, then apply one impairment at a time: delay/jitter, 5% loss, reordering or a 1 s one-way cut. Save the profile, direction, seed, activation point and packet log. Delay is one-way. A seed repeats decisions for the same packet stream, not GTA scheduling or ENet retransmissions.
4. **Check the right outcome.** `FPOL` is reliable, while `G_PED_SYNC` is unreliable sequenced. A delayed nomination can correctly expire. Use the officer owner's measured age of the echoed state, not the configured outage duration. [DelayedNomination](../modpack/tests/test_fair_police.cpp) already checks announcement at 100 vs. 101 ms and owner-side age at 1000 vs. 1001 ms without GTA. Require one assignment when fresh and otherwise valid, zero when stale, and no duplicates after recovery.

**Done when:** a clean two-client run passes with roles swapped, an induced disagreement names the first divergent event, and a captured decision failure can be replayed and reduced offline.

## Practical hints from the previous live runs

- Classic **1.0 US** only. Verify native calls against the managed executable. The last local instance was `dist/GTA-SA-Coop-Pack-0.5.5/instance` even though the release was v0.5.6. Discover or accept an explicit instance path and verify actual binaries; don't infer them from the folder name. Launch `Play-Modpack.cmd` directly, since `Play-Coop.cmd` can replace development files.
- Use separate disposable profiles and instance folders. In `coop/coop.ini`, `[game] user_dir` points to the **parent** of `GTA San Andreas User Files/GTASAsf1.b`. A short absolute path worked after a long path produced “Save file is not valid.” Use a copy of a local save. Keep saves, game assets and logs out of git. Never recursively follow asset junctions during cleanup.
- Useful settings: `[connect] mode=host`, `auto_connect=1`, `load_slot=1`; guest `mode=join`, `host=127.0.0.1`, same dedicated port. `[game] multi_instance=1`, `run_in_background=1`, `no_pause_menu=1`, `skip_intro=1`, `windowed=1`. Set `[server] internet=0` in the test server INI. Track only processes launched by the runner. `dev.py setup` remembers a game path and installs all hot-reloadable mods; isolate unrelated mods and avoid global restart commands.
- Previous probe: street near `(2490, -1660, 13.5)`, police bike `523`, patrol car `596`, native occupant setup `0x41C070`. Use actual ambient occupants. Check `Peds::Ambient`, `PatrolSeat`, `Busy` and vehicle creation flags; a scripted spawn may be ineligible. A moving passenger can wait in `704` indefinitely while the driver keeps going.
- Enable Fair Police explicitly with `[General] Enabled=1` and `Debug=1` in `scripts/FairPolice.ini`. Read `scripts/FairPolice.log` alongside `coop/coop.log`. Start with [dispatch.cpp](../modpack/mods/fair-police/dispatch.cpp), [AmbientPeds.cpp](../src/client/entities/ped/AmbientPeds.cpp) and the [dispatch rules](fair-police.md#dispatch-algorithm). Close GTA and the server before running the [full release checks](../modpack/TESTING.md).

## Milestone 1 validation

On 2026-12-15 the two commands above used the same save, game, loader, instrumented client and server hashes. Only `FairPolice.asi` differed. The original 0.5.5 payload failed at selection (`no officer`, zero assignments, 23.56 s total). The current 0.5.6 dispatch passed (23.84 s total, 0.63 s incremental build, 3.70 s scenario). The rider exited via `704`, temporary slot-1 task `508` cleared, and the rider walked 1.89 m with only `912` active. Startup dominates this cold loop.

## Milestone 1.5 validation

| Case | Live result | Total |
|---|---|---:|
| `ambient/civilian-snapshot` without Fair Police | PASS: released, locally owned, eligible and on foot | 20.29 s |
| `fair-police/bike-response` with 0.5.5 | Expected FAIL: `no officer`, zero assignments | 21.07 s |
| `fair-police/bike-response` with 0.5.6 | PASS: one assignment, exited, walked 1.54 m | 24.73 s |
| `fair-police/car-response` with 0.5.6 | PASS: one assignment, exited, walked 1.53 m | 25.73 s |

The three driver runs used the same save, game, loader, client and server hashes. During development a separate incident interrupted the car driver's patrol with flee task `911`. The test rejected that movement. The shared driver fixture now pauses random pedestrian and traffic generation before teleporting and restores both density settings on reset. An interruption still resets the walking measurement.

## Milestone 2 validation

`python tools/test.py fair-police/bike-response --game --keep-open --repeat 10` passed ten times in PID 16520, generations 1–10. All ten had separate run IDs, matching timelines, one assignment and verified cleanup. The first run took 24.01 s. The nine warm repeats had a median of 4.16 s total, including 0.35 s of overhead (total minus scenario time, no rebuild) and an 86 ms median mod reload. Actual NPC behavior varied between iterations.

In that same GTA process:

| Generation | Change | Result |
|---|---|---|
| 11 | Switch to original 0.5.5 via `--rerun-last --fair-police-asi …` | Expected `FAIL`: `no officer`, 2.50 s |
| 12 | Select current bike case again | `PASS`, 3.97 s including incremental build |
| 13 | Temporarily edit the ASI's debug message and `--rerun-last` | `PASS`, new message in `FairPolice.log` |
| 14 | Revert the debug edit and switch to car response | `PASS`, original message restored |
| 15 requested | Supply a non-DLL as the ASI | `SETUP_ERROR` at reload, no trigger or probe result, sandbox removed |

The standalone civilian case also passed twice in one process without the reload host. Its second iteration took 0.32 s.

## Milestone 3 validation

GTA PID 2792 ran the original 0.5.5 bike case, then the current bike and car cases. The original failed with `no officer`; both current cases passed through walking and cleanup.

| Live input | Offline comparison | Current dispatch |
|---|---|---|
| 35-tick bike failure | `9888194`: `no officer`, reduced to [2 ticks](../modpack/tests/bike-055.fpf) | One assignment on full and reduced inputs |
| 216-tick bike pass | Full trace | One assignment and one patrol retirement |
| 144-tick car pass | Deliberate `Cancel` instead of `ResumePatrol`: wrong mode, reduced to [4 ticks](../modpack/tests/car-retirement.fpf) | Correct assignment and retirement on both inputs |

Both reductions reproduced byte-for-byte. The car trace demonstrates that setting health to zero can precede observed death by one tick. Replay waits for the recorded dead snapshot. Cached runner timings were 0.015 s for `--native driver-exit` and 0.023 s for the reduced car replay, excluding Python startup.
