# Gameplay testing framework and NPC behavior

For the full system, see [how SA:COOP works](coop-architecture.md).

The [live regressions](gameplay-testing-roadmap.md#run-the-live-regression-milestone-1) run on a disposable host, with optional [warm reuse](#warm-reruns). `python tools/test.py --list` discovers cases without starting GTA. The Fair Police cases ask two questions: **Did Fair Police choose the right officer? Did GTA carry out the response and return the officer to patrol?**

## 1. What runs in a live test?

```mermaid
flowchart TD
    Cases["cases/suite/name.cpp"] --> Registry["registry.py<br/>Discover IDs and suite settings"]
    Manifest["mod.json + gameplay-tests.json"] --> Registry
    Registry --> Run["tools/test.py<br/>Select case and create run ID"]
    Run --> Build["build.py<br/>Compile client with probe"]
    Cases --> Build
    Build --> Host["host.py<br/>Copy save and deploy"]
    Host -->|Play-Modpack.cmd| Game

    subgraph Sandbox["Disposable host"]
        Game["GTA 1.0 US + coop.asi"] <-->|Local session| Server["coop-server.exe"]
        Game -->|Game thread| Probe["Scenario.cpp<br/>Read request and run selected plan"]
        Probe --> Fixtures["Fixtures.cpp<br/>Track player and spawned entities"]
        Probe -->|Bike or car| Police["PoliceResponse.cpp"]
        Probe -->|Civilian snapshot| Ambient["Check local ownership and eligibility"]
        Police -->|One synthetic sample| Pool["Live NPC snapshots"]
        Pool --> Mod["FairPolice.asi<br/>Observe and select"]
        Mod -->|Assign once| Bridge["AmbientPeds.cpp<br/>Check owner and task"]
        Bridge -->|Script command| NPC["GTA simulates the driver"]
        NPC -->|Each tick| Watch["Check exit, release and patrol"]
        Watch --> Reset["Restore fixtures and publish result"]
        Ambient --> Reset
        Fixtures --> Reset
    end

    Reset -->|result.json + timeline.jsonl| Check["registry.py<br/>Check run ID, case, completion and reset"]
    Mod -.->|FairPolice.log| PoliceCheck["fair_police.py<br/>Cross-check dispatch and movement"]
    PoliceCheck --> Check
    Check --> Report["summary.json<br/>Verdict and rerun command"]
    Host -.->|Launch error, crash or timeout| Report
```

Only the **damage sample** is synthetic. The [Fair Police fixture](../tools/gameplay_tests/probe/PoliceResponse.cpp) lets the real observer read a baseline, then changes the player's event, source and timestamp in one returned snapshot. It records assignment and retirement calls while forwarding them to the real client. The [verifier](../tools/gameplay_tests/fair_police.py) checks the trace against the mod log. The host collects artifacts per run and discards the private process tree and profile at session close.

For a faster decision-only check, [test_fair_police.cpp](../modpack/tests/test_fair_police.cpp) runs the same dispatch code against a fake `ambient::Api`, clock and packet transport. It can verify a request, but only the live test can show the rider actually walked away.

### Adding a case

1. Copy [civilian-snapshot.cpp](../tools/gameplay_tests/probe/cases/ambient/civilian-snapshot.cpp) to `tools/gameplay_tests/probe/cases/<suite>/<name>.cpp`. Use lowercase letters, digits and hyphens. Give the class a unique name. `static Registration<MyCase> myCase(__FILE__);` registers a factory under the same ID that Python derives from the path.
2. In `Plan()`, arrange the scene with [Fixtures](../tools/gameplay_tests/probe/Fixtures.h). Add `Setup(name, goal, deadline_ms, predicate)` for prerequisites and `Wait(...)` for gameplay assertions. Return `false` to try again next tick or use `Expect(condition, reason)` for an immediate failure. Capture persistent state by value or via `[this]`; the callbacks outlive `Plan()`.
3. Use `Observe()` for transitions that must be sampled every tick, `Record()` for named events and `Details()` for extra timeline fields. `Reset()` releases case-specific resources such as hooks. The [runtime](../tools/gameplay_tests/probe/Scenario.cpp) restores tracked entities and the teleported player on success and failure, and discards a changed world without reusing stale handles.
4. For a plugin, use its mod ID as `<suite>` and declare [test settings](#adding-a-test-suite) once per mod. Other folders such as `ambient` run with the co-op client alone. Run `python tools/test.py --list`, then `python tools/test.py <suite>/<name> --game`. The [bike](../tools/gameplay_tests/probe/cases/fair-police/bike-response.cpp) and [car](../tools/gameplay_tests/probe/cases/fair-police/car-response.cpp) cases share a driver-response verifier.

```mermaid
flowchart LR
    Ready["Solo free roam"] --> Plan["Plan once"]
    Plan --> Tick["Observe frame"]
    Tick --> Test{"Step condition"}
    Test -->|Pending| Tick
    Test -->|Met| Next{"Another step?"}
    Next -->|Yes, same frame| Test
    Next -->|No| Pass["Provisional PASS"]
    Test -->|Deadline or failed expectation| Failure["Setup: SETUP_ERROR<br/>Wait: FAIL"]
    Pass --> Reset["Reset and verify cleanup"]
    Failure --> Reset
    Reset --> Check["Publish and verify evidence"]
```

Step deadlines use wall time. Movement duration uses game time. Multiple steps may finish in one frame so the observer can catch a short-lived exit task on the first frame after assignment.

### Adding a test suite

Put `gameplay-tests.json` beside the source mod's `mod.json`. Either section can stand alone. For example, a mod with ID `traffic` and build target `traffic_sim` could use:

```json
{
  "live": {"trigger": "synthetic light change", "verifier": "traffic"},
  "native": {"sources": ["signals.cpp"], "named": true}
}
```

- **Live:** add `probe/cases/traffic/stop.cpp` and `traffic.py` under `tools/gameplay_tests/`. Define `verify(artifacts, result, rows)` there. The runner resolves the target, ASI name and hot-reload capability from `mod.json`, and collects the plugin log. Declare extra sandbox outputs such as `["snapshot.fpf"]` in `live.outputs` to clear and collect them per request. See [Fair Police](../modpack/mods/fair-police/gameplay-tests.json).
- **Paired:** implement `verify_pair(artifacts, report, results, rows)` in the verifier and select the two-client plan in `Plan()` with `Paired()` and `Observer()`. The [coordinator](../tools/gameplay_tests/pair.py) checks run identity, processes, local/peer IDs, per-client evidence and cleanup. The verifier compares decisions and native results and sets the overall verdict. See the [paired fixture](#paired-live-fixture).
- **What counts as a crash:** solo and paired runs end when a game process is gone or its `coop.log` reports an unhandled exception. `crash.log` alone does not end them: it also gets a stack when a load takes over 15 s. So a handled (`first-chance`) fault does not fail a run, and a game that hangs for good fails only at `--timeout`. Read `crash.log` in the artifacts also after a PASS.
- **Native:** add `modpack/tests/test_traffic_sim.cpp`. `sources` lists the mod-relative C++ files to link with the test, excluding the plugin entry point. For one executable with no filters omit `named`. A test that loads a fixture DLL can specify its source filename under `modpack/tests` as `fixture`, as in [hot reload](../modpack/hot-reload/gameplay-tests.json).
- **Built-in client feature:** put a native-only manifest in the feature's folder under `src/client/features/` or `src/client/entities/`, such as `features/discord/gameplay-tests.json` or `features/story/jobs/gameplay-tests.json`. Since these features share the client target, give each a unique top-level `name` matching `test_<name>.cpp`. List feature-relative files in `native.sources` and any `src/common` translation units in `native.common`. See [Discord Presence](../src/client/features/discord/gameplay-tests.json). Disposable GTA profiles disable Discord publishing; the native IPC suite uses private test pipes.
- **Named cases:** include [NativeCases.h](../modpack/tests/NativeCases.h), construct `NativeCases run(argc, argv);` in `main`, guard each test with `if (run("stop")) TestStop();`, then `return run.Result();`. Names stay with their tests. See [Gasoline](../modpack/tests/test_gasoline.cpp). Verify with `python tools/test.py --list-native` and `python tools/test.py --native traffic-sim/stop`. The live case is `traffic/stop`; the native name comes from the build target with underscores rendered as hyphens.
- **Replay:** with both sections present, add `"replay": {"capture": "road.trc", "adapter": "traffic_replay.cpp", "source": "signals.cpp"}`. Choose a unique file extension. The runner collects the primary capture automatically and links the adapter under `tools/gameplay_tests/` with `native.sources`. `--replay-source` replaces just the declared source. Save regression files with that extension in `modpack/tests/`. See [Gasoline's manifest](../modpack/mods/gasoline/gameplay-tests.json).

### Adding a generated check

Register `run.Generate("property-stop", Stop);` alongside the ordinary native cases. In `void Stop(Property& p)`, set up a fresh fixture, vary inputs with `p.Pick(low, high)` (inclusive), record the important ones with `p.Input("delay-ms", delay)` and use `p.Check("stopped", expected, actual)` at each relevant transition. Use literal slug labels and integer values. The [trial helper](../modpack/tests/Property.h) records the first disagreement, including the latest inputs. See `IncidentBoundary` in [Fair Police](../modpack/tests/test_fair_police.cpp) and `CanisterInterruption` in [Gasoline](../modpack/tests/test_gasoline.cpp).

To prove the property catches a regression, add a `mutations` mapping under `native` in `gameplay-tests.json`. For example:

```json
"mutations": {
  "station-price": {
    "source": "fuel_sim.cpp", "case": "property-pump-billing", "assertion": "station-price",
    "before": "std::min<int32_t>(20, f.playerMoney)", "after": "std::min<int32_t>(200, f.playerMoney)"
  }
}
```

`source` must be a linked native source. Pick a unique literal `before` string and a single behavioral change. Run the [generated checks](gameplay-testing-roadmap.md#generated-checks-and-failure-diagnosis) and confirm that the counterexample makes sense. A surviving change can indicate an untested branch or a seed range that never exercises it.

### Warm reruns

```mermaid
flowchart TD
    Command["--keep-open or --repeat"] --> Build["Incremental build once per command"]
    Build --> Match{"Compatible live job and save?"}
    Match -->|No| Start["Start isolated GTA + server<br/>Wait for probe PID and save load"]
    Match -->|Yes| Fresh
    Start --> Fresh["Fresh run ID, log offsets and outputs"]
    Fresh --> Plugin{"Mod case?"}
    Plugin -->|Yes| Copy["Atomic copy to scripts/hotreload"]
    Copy --> Confirm{"New generation in this PID<br/>and matching shadow SHA-256?"}
    Confirm -->|No| Error["SETUP_ERROR before trigger"]
    Confirm -->|Yes| Request
    Plugin -->|No| Request["Publish request.txt"]
    Request --> Case["New case object<br/>Check expected DLL on game ticks"]
    Case --> Verify["Restore fixture, verify evidence<br/>and recheck generation"]
    Verify -->|Repeat| Fresh
    Verify -->|Keep open| Idle["Ready for next command"]
    Verify -->|Done or invalid reset| Close["Close job and remove sandbox"]
    Error --> Close
    Idle -->|Close or idle timeout| Close
```

The [session owner](../tools/gameplay_tests/warm.py) holds the Windows job between commands. The [reload check](../tools/gameplay_tests/reload.py) uses the host's successful load record, the PID-specific shadow directory and the bytes of the requested ASI. Every mod iteration gets a fresh generation, including unchanged builds, to clear dispatch state. The probe creates a fresh scenario object and drops it after reset. GTA's world and clock continue between runs; use a cold run when testing save-load behavior.

`request.txt` holds the case, run ID and shadow DLL on its first line. An optional second line reaches the case as `Args()`. Pass per-run input there, not in an environment variable: a running GTA keeps the environment it started with. [Route batches](gameplay-testing-roadmap.md#batches-of-self-driving-routes) use it, and [route_batch.py](../tools/gameplay_tests/route_batch.py) replaces a game that can't be reused instead of ending the batch.

### From a live incident to offline replay

[Trace.h](../tools/gameplay_tests/Trace.h) provides the rolling buffer, checksummed binary I/O, bounded reader and reduction trials. Each adapter supplies a versioned header, tick layout, input validation and independent decision checks. [capture.py](../tools/gameplay_tests/capture.py) checks the run ID, version, size and checksum before the live verifier relates the capture to the scenario. Replaying a directory requires exactly one primary capture.

#### Fair Police

```mermaid
flowchart TD
    Fixture["Driver fixture<br/>Pin baseline, damage and incident end"] --> Bridge
    Game["GTA ambient API"] --> Bridge["Recorder wraps the API<br/>on the game thread"]
    Bridge -->|Same inputs| ASI["Live Fair Police"]
    Bridge --> Ring["Rolling snapshots<br/>ordered pool, clocks and query answers"]
    Packets["Received FPOL packets"] --> Ring
    Ring -->|Reset or F8| Capture["Versioned .fpf file"]
    Capture --> Check{"Complete, valid inputs?"}
    Check -->|No| Invalid["SETUP_ERROR"]
    Check -->|Yes| Replay["Fresh Dispatch<br/>Receive then Tick, recorded clocks"]
    Replay --> Oracle{"Right driver and target?<br/>No send or duplicate?<br/>Resume after observed death?"}
    Oracle -->|Yes| Pass["Decision PASS"]
    Oracle -->|No| Fail["Decision FAIL"]
    Fail --> Reduce["Try removing unpinned ticks"]
    Reduce --> Trial{"Same failure on fresh replay?"}
    Trial -->|Yes| Keep["Keep smaller trace"]
    Trial -->|No or missing input| Restore["Restore removed ticks"]
    Keep --> Saved["Save reduced regression"]
    Restore --> Saved
```

The [recorder](../tools/gameplay_tests/probe/Recorder.cpp) sees the actual pool **after** the fixture changes one damage sample. It also reads the three roles, idle task and streaming readiness at the trigger. This matters when an older build never queried the seated officer. The [replayer](../tools/gameplay_tests/replay.cpp) prefers the ASI's actual query answers. A missing input outside that fallback is a setup error. Neither the live log nor `result.json` decides the replay verdict.

The saved bike case ends at the assignment request. There is no task token from the old build to follow. The car case includes a token, task observations and the subsequent death, so it checks the retirement mode too. Only the live probe measures exit and walking. See [offline commands and comparison](gameplay-testing-roadmap.md#offline-dispatch-and-replay).

#### Gasoline

The [fuel fixture](../tools/gameplay_tests/probe/GasolineFixture.cpp) starts each sample when `FuelSim` consumes the test override. This avoids counting the plugin's earlier frame read twice. [GASFLT01](../tools/gameplay_tests/FuelFlight.h) stores frame and vehicle snapshots, pump and nearest-vehicle answers, the seed, buy pulse and hold input. The fixtures assume a solo host, default settings and no manual input. Incoming fuel packets mark the recording incomplete.

The [adapter](../tools/gameplay_tests/fuel_replay.cpp) initializes money and engine state from the baseline. Each trial applies its own debits and engine commands, so an overcharge recorded in later frame snapshots cannot contaminate the corrected run. It checks fuel, inventory, stall, engine, price and payment count on each tick. Reduction preserves the contiguous prefix through the first failure and the seed: deleting interior ticks could change the clamped elapsed time. A prefix pass covers only the retained decisions. Use the full live case to verify the final balance and native engine state.

## 2. Who controls an NPC?

The **victim's client selects** the officer. The **officer's client assigns** the task. In the solo regression these are the same client. The paired fixture exercises the remote branch.

```mermaid
sequenceDiagram
    participant V as Victim owner
    participant S as Co-op server
    participant O as Officer owner
    participant G as Owner's GTA
    participant M as Other clients

    V->>V: Observe hit and rank officers
    alt Officer is local (bike regression)
        Note over V,O: Same client. Dispatch calls Commit directly.
    else Officer belongs to another client
        V->>S: FPOL + network IDs
        S-->>O: Nomination + sender
        O->>O: Resolve IDs and check freshness
    end
    O->>O: Check owner, range and availability
    alt Accepted
        O->>G: Assign once
        loop While responding
            G-->>O: Task, target and seat
            opt NPC streamed on other clients
                O-->>S: Regular NPC state
                S-->>M: Relay owner state
                M->>M: ApplyMirror replays movement
            end
        end
        O->>O: Retire the matching response
    else Rejected
        O->>O: Stop without a fallback
    end
```

- [Peds.cpp](../src/client/entities/ped/Peds.cpp) tracks owners and network IDs. `ScanOwned` runs at most once per 50 ms; `Capture` includes ambient eligibility. `ApplyMirror` updates remote copies before GTA processes the frame. A mirror does not independently dispatch.
- [AmbientPeds.cpp](../src/client/entities/ped/AmbientPeds.cpp) exposes [snapshots and task operations](../src/client/shared/api/AmbientPedApi.h). It checks local handle generations, vehicle seats and the exact task and target. A local NPC can participate before it has a network ID.
- [dispatch.cpp](../modpack/mods/fair-police/dispatch.cpp) handles selection, reservations, cooldowns and retirement. [coop_sync.cpp](../modpack/mods/fair-police/coop_sync.cpp) handles cross-owner nominations. Those packets are separate from regular NPC movement updates.

### Paired live fixture

```mermaid
sequenceDiagram
    participant V as Observer
    participant R as Test coordinator
    participant O as Officer owner
    O->>R: Roster after native seat and network announcement
    R->>V: Run ID and NPC network IDs
    V->>V: Resolve both mirrors and sample baseline
    V->>R: Armed
    R->>V: Direct path ready or guest impairment active
    V->>V: Inject one victim observation
    V->>O: Real FPOL via server
    alt Fresh
        O->>O: Assign once and observe exit
        V->>R: Mirror on foot
        R->>O: Exit confirmed
        O->>O: End incident, verify release and walk
        O->>R: Patrol confirmed
        R->>V: Start mirror movement check
    else Expired during fault
        O->>R: Echoed state older than 1000 ms
        R->>V: Observe recovery without assignment
    end
    V->>R: Converged
    R->>O: Finish and restore fixtures
```

The [fixture](../tools/gameplay_tests/probe/PolicePair.cpp) exchanges one-shot barriers through atomic files. Only `armed` is acknowledged to its sender; other barriers cross games. Player and NPC updates and nomination bytes travel through the game's own session. The [verifier](../tools/gameplay_tests/fair_police.py) reconstructs the expected packet independently, compares the owner callback, then checks the two timelines. It compares visible movement instead of requiring a mirror to run the owner's task tree. See [commands and tolerances](gameplay-testing-roadmap.md#4-reproduce-multiplayer-only-bugs).

Replay `observer/` to verify the outgoing channel, tag, IDs, branch and echoed time. Replay `owner/` to feed the recorded packet into `Dispatch::Receive` before `Tick`, preserving the baseline and receipt during reduction. The live comparison checks the actual sequence; a shortened observer recording starts with a different sequence clock.

### Far owner fixture

[far-owner.cpp](../tools/gameplay_tests/probe/cases/ambient/far-owner.cpp) asks whether a player's street life depends on the distance to the other player. It runs with the co-op client alone, so [registry.py](../tools/gameplay_tests/registry.py) names its verifier in `CORE_PAIRS` instead of a mod manifest. It observes and changes no density, mission or AI setting.

```powershell
python tools/test.py ambient/far-owner --coop --instance PATH
python tools/test.py ambient/far-owner --coop --observer guest --instance PATH
```

1. **Population:** the owner stays in one street. The observer visits 1000, 100, 75, 50, 75 and 100 m. The same 75 m is sampled on the way in and out, because the guest stops making people at 60 m and starts again at 90 m.
2. **Announcement:** with the observer back at 1000 m, the owner spawns a civilian and loops a stock clip on it. The civilian has ID 0 until the observer comes within range. It must then get an ID with the same handle, and the clip must not restart.
3. **Transfer:** the observer stands near the civilian and the owner leaves. The observer's copy must keep its handle, change its owner and get a new ID.

[far_owner.py](../tools/gameplay_tests/far_owner.py) names the first contradiction, such as `actor-missing`, `actor-slot-reused`, `clip-restarted` or `far-population`. A mission, a scene or zero pedestrian density gives `SETUP_ERROR`, since each explains an empty street by itself. The summary reports whether the pose stays after the transfer but does not judge it.

## 3. Where does the bike regression diverge?

```mermaid
flowchart TD
    Rider["Only eligible officer: bike driver<br/>Slots 3 / 4: 711 / 709"] --> Hit["One fresh synthetic incident"]
    Hit --> Pick{"Does selection include the rider?"}
    Pick -->|0.5.5: no| Fail["FAIL at selection<br/>no officer · zero assignments"]
    Pick -->|0.5.6: yes| Exit["One matching response: 1000 / 709<br/>Child 704 starts the exit"]
    Exit --> Foot["On foot: 1000 / 912<br/>Same root task and suspect"]
    Foot --> Release["Probe ends incident<br/>Dispatch retires response: empty / 912"]
    Release --> Clear{"Slots 0–2 clear?"}
    Clear -->|No| Wait["Discard movement during temporary tasks"]
    Wait --> Clear
    Clear -->|Yes| Walk["Measure uninterrupted walking<br/>Only wander 912 active"]
    Walk -->|Interrupted| Wait
    Walk -->|At least 1.5 m and 800 ms| Reset["Remove fixture and restore player"]
    Reset --> Verify["PASS only after evidence verification"]
```

Read `timeline.jsonl` at the first missing transition. `704` is a child of `1000`, not another primary slot. Empty slot 3 above wander (`912`) is healthy for a dismounted rider. Empty slot 3 above stand-still (`203`) can indicate a [displaced foot patrol](troubleshooting.md#npcs-standing-still-after-a-scripted-task-10-us).
