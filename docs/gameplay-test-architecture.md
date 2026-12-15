# Gameplay testing framework and NPC behavior

For the full system, see [how SA:COOP works](coop-architecture.md).

The [live regressions](gameplay-testing-roadmap.md#run-the-live-regression-milestone-1) run on a disposable host, with optional [warm reuse](#warm-reruns). `python tools/test.py --list` discovers cases without starting GTA. The Fair Police cases ask two questions: **Did Fair Police choose the right officer? Did GTA carry out the response and return the officer to patrol?**

## 1. What runs in a live test?

```mermaid
flowchart TD
    Cases["cases/suite/name.cpp"] --> Registry["registry.py<br/>Discover IDs and suite settings"]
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
4. Run `python tools/test.py --list`, then `python tools/test.py <suite>/<name> --game`. A new suite runs with the co-op client alone. To deploy a plugin or independently check its evidence, add suite settings in [registry.py](../tools/gameplay_tests/registry.py). The [bike](../tools/gameplay_tests/probe/cases/fair-police/bike-response.cpp) and [car](../tools/gameplay_tests/probe/cases/fair-police/car-response.cpp) cases share a driver-response verifier.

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

### From a live incident to offline replay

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

## 2. Who controls an NPC?

The **victim's client selects** the officer. The **officer's client assigns** the task. In the solo regression these are the same client. The remote branch below is existing co-op behavior, outside the solo test.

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
