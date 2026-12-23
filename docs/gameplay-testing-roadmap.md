# Roadmap: reproduce a free-roam bug and rerun it fast

The goal is to go from a bug report to one repeatable command, then edit, rerun and see the first place behavior diverges.

See the [Mermaid diagrams for the framework, NPC ownership and driver response](gameplay-test-architecture.md) and [how to add a case](gameplay-test-architecture.md#adding-a-case).

## Run the live regression (milestone 1)

From the repo root on Windows, use Python 3.11+ with `pywin32`, the repo's llvm-mingw toolchain, and a managed classic 1.0 US instance. The default looks for exactly one `dist/*/instance/instance.json`; override with `--instance "...\instance"`.

Cases start from a generated clean save, not your own. The first run makes it: a new game with the prologue ended, the story's threads off, all cities open and CJ on Grove Street at noon ([CleanSave.cpp](../tools/gameplay_tests/probe/CleanSave.cpp)). It is kept in `build/test-saves/` and made again when `main.scm` or the generator changes. A personal save can start a mission as it loads, which ends every case with `lost free-roam session`. Use `--save "...\GTASAsf2.b"` only to reproduce a bug that needs that save. Either one is copied to slot 1 in a private profile.

The test server listens on 127.0.0.1 only (`local_only=1` in its `server.ini`), so Windows Firewall has nothing to ask about. Test builds also leave the desktop cursor alone ([Desktop.cpp](../tools/gameplay_tests/probe/Desktop.cpp)).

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

- `--keep-open` keeps one managed job per checkout until `--close` or 15 minutes idle. `--rerun-last` remembers the case, instance, save, binary override and keep-open preference. Use `--asi PATH` to compare a plugin binary (`--fair-police-asi` still works for Fair Police). Select an explicit case without an override to build the current mod again.
- `--repeat N` builds once, stops at the first non-pass and writes a new evidence directory per iteration. Without `--keep-open`, the session closes after the batch. Close the session before running the full release checks.
- A new client (including probe changes), server, reload host, save, game, loader, launcher or plugin selection requires a new process. A changed Fair Police binary reloads in place. The same mod also reloads between unchanged runs to clear its state. The [warm lifecycle](gameplay-test-architecture.md#warm-reruns) shows when the request can start.
- Compare `game_pid`, `generation`, `shadow`, `sha256` and `reused` in the summaries. `DevHotReload.log` and `FairPolice.log` contain this iteration's new lines. A failed reload is a setup error. A failed reset, crash, timeout or invalid evidence closes the session.

## Batches of self-driving routes

```powershell
# Every route and car in the file, three times, in one GTA process
python tools/test.py self-driving/route-drive --game --routes tools/gameplay_tests/routes/san-fierro.json --repeat 3
# The same drives with a new GTA for each one
python tools/test.py self-driving/route-drive --game --routes tools/gameplay_tests/routes/san-fierro.json --repeat 3 --fresh
```

A route has a `name`, vehicle model IDs in `cars`, a `start`, a `heading` in degrees and a `pin`. The player's car drives it in Hurry with live traffic. Repeats are interleaved, so drift over a session affects all routes alike.

- Each drive ends as `arrived`, `ended early`, `stuck` (within 8 m for 40 s), `wrecked` or `time limit` (180 s). Only `arrived` is a `PASS`, but every one of these counts as measured. After a clean ending, including a clean `stuck` or `time limit`, the batch goes on in the same game. If the case reports `clean: false`, the next drive starts a new one.
- A crash, timeout or failed reset is recorded with its error. The next drive starts a new game. Three drives in a row without a measurement stop the batch.
- `build/test-runs/<batch-id>/batch.json` is rewritten after every drive and holds the rows and a summary per route and car. Each drive's own folder has its timeline, logs and `summary.json`.
- Nothing is recorded by default. Add `--record-ride` for a `.ride` file per drive, moved from `%TEMP%\SelfDriving` to the drive's folder. It takes about 1.4 MB per second of driving, or 70-200 MB per drive.
- The exit code is 0 when every drive was measured, whatever the outcomes.
- Every drive starts at noon in sunny weather with all traffic, wrecks and fires cleared. Afterwards the driving skill is restored and the wanted level cleared. Health and armour are restored if the player survived; a dead player is not revived. Traffic is random, so compare builds in the simulator, not by repeated live drives.
- To compare builds, run one batch per build (`--asi PATH` for a plugin binary). `--planner-settings` needs `--fresh`.

## Offline dispatch and replay

Use the Windows llvm-mingw toolchain from `tools/get-toolchain.ps1`. These commands need no game files, instance, save, running server or ASI.

```powershell
python tools/test.py --list-native
python tools/test.py --native delayed-nomination
python tools/test.py --native fair-police/driver-exit
python tools/test.py --native gasoline
python tools/test.py --native gasoline/station
python tools/test.py --native
python tools/test.py --changed
python tools/test.py --replay modpack/tests/bike-055.fpf
python tools/test.py --replay modpack/tests/car-retirement.fpf
python tools/test.py --replay modpack/tests/pair-observer.fpf
python tools/test.py --replay modpack/tests/pair-owner.fpf
python tools/test.py --replay modpack/tests/pair-expiry.fpf
python tools/test.py --replay modpack/tests/station-price.gfl
python tools/test.py --replay modpack/tests/drain.gfl
python tools/test.py --replay modpack/tests/canister.gfl
```

`--native` runs all discovered native suites. An exact suite name runs that executable (`ped-robbery` and `ped_robbery` both work). `suite/substring` searches one named suite; a bare case substring searches all named suites. For example, `eligibility` runs matching Fair Police and Gasoline cases. Unknown filters and attempts to filter a whole-program suite fail. `--list-native` builds the named programs as needed and queries their `--list` output. Saved replays run separately.

`--changed` selects native suites by paths changed since HEAD, including staged and untracked files. It also checks saved replays for changes to a replay-enabled suite, adapter or capture. [native.py](../tools/gameplay_tests/native.py) caches assertion-enabled executables under `build/gameplay-tests/`, checking compiler stamps, flags and hashes of the sources and transitive project headers from compiler depfiles.

The live fixtures write `dispatch.fpf` or `fuel.gfl` beside `timeline.jsonl`. Pass the run directory or the file to `--replay`. Replay builds the **current source**, even when the capture came from an older ASI. Supply a compatible `.cpp` with `--replay-source` to compare another implementation. `--dispatch-source` remains a Fair Police alias. See the [Gasoline pricing example](gasoline-mod.md#c-offline-replay). To compare the original seated-officer bug in a source checkout with history:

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

See the [recorder and replay diagram](gameplay-test-architecture.md#from-a-live-incident-to-offline-replay). The recorder runs during a driver fixture. It retains up to 30 seconds or 4096 ticks plus pinned markers within that count. Press F8 during the case for `snapshot.fpf`; cleanup writes `dispatch.fpf` on success or failure. `summary.json` records its tick count, truncation flag and SHA-256. A snapshot before the local trigger or incoming nomination is diagnostic only. `PASS selection` checks the assignment request; `PASS selection + retirement` also checks the release decision. Paired captures can also report `PASS nomination` or `PASS stale rejection`. Verify actual motion and task restoration in GTA.

## Generated checks and failure diagnosis

```powershell
python tools/test.py --properties
python tools/test.py --properties gasoline/pump-billing --seed 82713 --trials 1000
python tools/test.py --mutations
python tools/test.py --mutations fair-police/on-foot-only --seed 3 --trials 1
# Use the artifact directory printed by a live, property or mutation run.
python tools/test.py --diagnose build/test-runs/RUN_ID
```

`--properties` runs generated cases against the current code. `--mutations` checks whether those cases catch specific, deliberately introduced bugs. Both accept an exact suite or `suite/name`; omit the `property-` prefix shown by `--list-native`. The default is 128 consecutive seeds starting at 0. Request 1–10,000 trials within the unsigned 32-bit seed range. Each seed starts with a fresh fixture and its own random stream. The ordinary `--native` run includes the default property checks; comparison builds are separate.

The [mutation runner](../tools/gameplay_tests/properties.py) first requires a passing control over the same seeds. It edits one copy under `build/gameplay-tests/`, links a separate executable and repeats the first counterexample in a fresh process with that single seed. `DETECTED` requires the specified assertion and identical inputs, expected value and observation. A surviving mutation, wrong assertion or failing control exits 1. An ambiguous source edit, compiler error, crash, invalid output or non-repeating counterexample is a setup error (exit 2).

Read `summary.json` for the file, line, input values, assertion and rerun. `--diagnose` prints JSON without launching the game or compiler. For a live divergence, `divergence_line` points into `timeline.jsonl`; `timeline_changes` gives the first nearby row and changes through one row after the failure. Without a measured divergence the report labels the last non-reset event instead. `replay_current_source` uses today's code, while `rerun` retains live overrides. Diagnostic exit 0 means the report was read successfully; use its `verdict` for the test outcome.

## Other checks

Run from the repo root on Windows. Read [AGENTS.md](../AGENTS.md) and [troubleshooting](troubleshooting.md) first.

```powershell
# Dispatch, relay and saved decision regressions, no GTA required
python tools/test.py --native fair-police
python -m unittest modpack.tests.test_fair_police modpack.tests.test_replay -v

# Incremental builds: use the target you changed
python tools/build.py fair_police
python tools/build.py client
```

The [C++ tests](../modpack/tests/test_fair_police.cpp) drive dispatch with synthetic snapshots and a controllable clock. The [replay tests](../modpack/tests/test_replay.py) exercise saved captures, invalid inputs, comparison builds and reduction. Check for skipped tests if the compiler is missing.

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

### 3.5A. Verify gameplay over time - implemented

[Gasoline](gasoline-mod.md#4-test-scenarios) is the second reference suite. When adding a case:

1. Label synthetic actions. Record the request and when the simulation consumes it. Use the simulation clock for duration and rate checks; keep the runner's wall clock for deadlines.
2. Record the mod's decision and read the actual game outcome separately. Bind observations to the intended entity, including the network ID once assigned. A successful callback alone cannot establish that the right car restarted.
3. Use [temporal assertions](../tools/gameplay_tests/temporal.py) for ordered milestones, unique events, stable identity, continuous observations and rates. Compare intermediate values, the threshold crossing and completion. Missing evidence invalidates the run. A measured contract violation produces `FAIL` with `divergence` in `summary.json`.
4. Prove the checks fail. Remove a middle sample, substitute another vehicle or change a price while keeping all totals internally consistent. See [negative evidence tests](../modpack/tests/test_gasoline_evidence.py). For a real comparison, build the changed ASI separately and run `python tools/test.py gasoline/station-refuel --game --asi PATH`. The `$200/s` variant must fail native and live checks on the first payment.

### 3.5B. Discover suites and filter native cases - implemented

[Test manifests](gameplay-test-architecture.md#adding-a-test-suite) next to `mod.json` declare the live verifier, additional artifacts, native sources and fixture DLL. The runner uses the existing mod registry for build targets, ASI names and hot-reload support. [Manifest tests](../modpack/tests/test_gameplay_manifests.py) add a temporary mod without touching the runner and check missing and invalid settings. [Native tests](../modpack/tests/test_native.py) check that every test program has a role and that filters run the intended cases.

### 3.5C. Reuse capture, replay and reduction - implemented

Fair Police and Gasoline share [capture and reduction infrastructure](gameplay-test-architecture.md#from-a-live-incident-to-offline-replay). Gasoline replay passed the live canister (53 ticks), drain (152) and normal station (410) recordings.

The `$200/s` ASI charged `$3,200`. Both the live verifier and the same source offline rejected the first payment at tick 27 (1,047 ms live): expected `-20`, observed `-200`. Reduction kept 27 of 405 ticks. The corrected source passed both the prefix (`$20`) and the whole capture (`$320`). A fresh 74-tick Fair Police bike run reduced to a two-tick selection regression against `9888194`; current dispatch passed it.

### 3.5D. Generated properties, mutation checks and diagnostics - implemented

[Generated checks](#generated-checks-and-failure-diagnosis) passed 2,000 seeds per property (10,000 trials). Seven deliberate edits were detected:

| Suite | Generated conditions | Detected changes |
|---|---|---|
| Fair Police | Incident age, distance, visibility, seat state, streaming delay, completion and interruption | Ignore seated officers, reject an incident at exactly 250 ms, cancel a completed patrol |
| Gasoline | Uneven frame times, pauses, network ID assignment, fuel and wallet levels, interrupted canister holds | Charge `$200/s`, double the frame clamp, halve idle consumption, ignore a released key |

As a negative control, the seated-officer mutation survived seed 0 alone and the runner exited 1. Seed 3 detected the missed assignment and reproduced it in a fresh process. Diagnosing the live station comparison located the native debit and failed state check on consecutive timeline lines at tick 27.

### 4. Reproduce multiplayer-only bugs

```powershell
# Direct loopback, swapping the player who observes the incident.
python tools/test.py fair-police/bike-response --coop
python tools/test.py fair-police/bike-response --coop --observer guest
python tools/test.py fair-police/car-response --coop

# Apply one fault only after both clients resolve the fixture.
python tools/test.py fair-police/bike-response --coop --network delay
python tools/test.py fair-police/bike-response --coop --observer guest --network cut --seed 3
python tools/test.py fair-police/bike-response --coop --network loss --direction from-guest --seed 42

python tools/test.py --diagnose build/test-runs/RUN_ID
python tools/test.py --replay build/test-runs/RUN_ID/observer
python tools/test.py --replay build/test-runs/RUN_ID/owner
```

The [paired runner](../tools/gameplay_tests/pair.py) starts two disposable games, each with a private profile and Windows job. It verifies the host loaded the save copy and the guest loaded the transferred world. `--coop` is a cold run (90 s process deadline). `--rerun-last` remembers the roles and network settings.

**Read the first disagreement.** `observer/` is the victim's client and `owner/` controls the officer and suspect. Each has a timeline, result, plugin and client logs and decision capture. `summary.json` links the traces and indexes named events by line. Follow nomination → receipt → owner decision → assignment → owner exit → mirror exit → retirement → patrol → convergence. Correlate by run ID, sender, sequence and `(owner, net_id)` within one ownership interval. The fixture rejects a handoff. Both NPCs must be announced; zero denotes the sender in the [victim field](fair-police.md#cross-owner-nomination). Handles, world generations, task slots and absolute clocks are local to each game.

**Fault profiles.** The [loopback relay](../tools/gameplay_tests/network.py) borrows the one-way impairment idea from [Chaos](https://github.com/cranebeaker/coop-anything/tree/main/tools/chaos). Only the guest uses it. Default direction follows the nomination (`to-guest` for host observer, `from-guest` for guest observer). `delay` adds 150 ms, `jitter` adds 40–160 ms, `loss` drops 5%, `reorder` holds 10% for 120 ms and `cut` drops one second of traffic. `packets.jsonl` records metadata: arrival number, direction, size, relative arrival and forwarding times, scheduled delay (−1 for drop) and any packets pending at shutdown. A seed repeats draws on the same packet stream; scheduling and ENet retransmissions can vary. A fault run with no affected packets or a reorder run with no overtaking is inconclusive (`SETUP_ERROR`).

**Expected outcomes.** `FPOL` is reliable; `G_PED_SYNC` is unreliable sequenced. The owner measures the echoed state age on its own clock. Up to 1000 ms, require one assignment, the matching exit, release and 1.5 m of uninterrupted patrol for at least 800 ms. The mirror must exit within 10 s, then move at least 1 m over at least 600 ms after patrol confirmation, with a final update at most 500 ms old and separation at most 3 m. Above 1000 ms a fault case must show the rejection, zero assignments and both drivers still seated through a 1.5 s recovery window. A direct run must always exercise the fresh path. [DelayedNomination](../modpack/tests/test_fair_police.cpp) checks the exact 1000/1001 ms boundary and late announcements offline.

**Negative control.** With an isolated `on-foot-only` build, the observer reported `no officer`. The first disagreement was `nomination`, before the owner timed out. The observer capture shrank from 158 ticks to [2](../modpack/tests/pair-observer.fpf). A separate owner capture exposed `cancel-patrol` offline and shrank from 111 ticks to [4](../modpack/tests/pair-owner.fpf). Both reduced files pass current dispatch. Replay the role that received the triggering input; an owner that never received a nomination has no decision to replay.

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

## Milestone 4 validation

See the [post-merge test review](gameplay-test-review.md) for negative controls that exposed gaps in the evidence checks and the proposed acceptance tests.

The two direct bike runs took 44.34 s and 50.86 s including both game launches. A temporary interruption in the guest-observer run restarted the owner's patrol measurement before the final uninterrupted walk. The solo warm path also passed twice in one process (24.44 s cold, 4.12 s warm).

| Observer | Fixture and profile | Measured age on officer owner | Result |
|---|---|---:|---|
| Host | Bike, direct | 80 ms | One assignment, 1.02 m final separation |
| Guest | Bike, direct | 33 ms | One assignment, 0.25 m final separation |
| Host | Bike, delay | 241 ms | One assignment, 0.78 m final separation |
| Guest | Car, jitter, seed 42 | 114 ms | One assignment, 0.53 m final separation |
| Guest | Bike, loss, seed 42 | 33 ms | 10 datagrams dropped, one assignment |
| Host | Bike, reorder, seed 42 | 241 ms | 14 datagrams overtaken, one assignment |
| Guest | Bike, cut, seed 3 | 1206 ms | Rejected, no assignment or exit |
| Host | Bike, cut, seed 42 | 1527 ms | Rejected, no assignment or exit |

Both sides of all eight runs passed offline replay. Raising the freshness limit from 1000 to 3000 ms in an isolated comparison source incorrectly assigned the officer on the last run. Its 81-tick owner recording shrank to [2 ticks](../modpack/tests/pair-expiry.fpf); current dispatch rejects it. The recorder samples alternate lookups before draining a nomination, so a replay can exercise the path skipped by the live rejection.
