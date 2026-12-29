# Self-driving planner

NPC rides and driver-seat AI share this planner. At the configured interval it copies the
current GPS route and nearby live GTA pools into owning world snapshots, predicts nearby vehicles
and pedestrians and checks candidate trajectories. `FollowPlan` then runs on every game tick to
refresh the co-op physics override.

The planner applies a selected trajectory only when its hard feasibility checks pass. If route
geometry is missing, no safe candidate is available, or the plan expires, it brakes and retries;
it does not execute the planner's minimum-violation fallback or switch to another controller.
`SelfDrivingGetPlannerStateV1` exposes current planner status and candidate/actor counts.

[Settings](self-driving.md#settings) are in `scripts/SelfDriving.ini`.

## Building the Blood planner

Install the repo's LLVM-MinGW toolchain, then run these from the worktree root on Windows:

```powershell
python tools/blood_driver.py
python tools/build.py self_driving
python tools/test.py --native self-driving
Push-Location modpack/mods/self-driving/blood
../../../../build/blood/bin/blood.exe test --engine vm
Pop-Location
```

[The installer and compiler adapter](../tools/blood_driver.py) verifies the Blood 0.0.26 Windows archive by SHA-256 and unpacks it into `build/blood/` without changing PATH. Alternatively, set `BLOOD` to an existing 0.0.26 executable. Builds use the local SDK offline. The mod, native tests and replay tools link the same content-keyed i686 objects. Players need no extra DLL or service.

Blood does not officially target i686 Windows. We take the **application** LLVM IR from its wasm32 target, remove target-specific attributes, keep bounds and argument checks as traps, and compile with i686 Clang. No WebAssembly code or Blood runtime runs in GTA. This is experimental: keep [the C ABI](../modpack/mods/self-driving/blood_driver.h) to scalars, borrowed slices and flat caller-owned records. Do not pass C++ containers, allocate in the exports or change compiler versions without rechecking the IR and native tests.

[Blood](../modpack/mods/self-driving/blood/) decides tick reuse, FLOW/THREAD transitions, forecast uncertainty, speed profiles, braking envelopes, nearest-path projection, longitudinal demand, dynamic box clearances, tracking and lane costs, terminal feasibility, candidate selection and follower feedback. C++ owns GTA sampling, actor motion, the lattice, axle simulation, swept contacts, recovery search and pedal application. A different vehicle or a clock rewind discards the previous ride state; rerouting on the same car preserves an active manoeuvre. Invalid or non-increasing samples cannot win selection. Empty prediction modes are ignored, and initial contact allowances are per mode, not per actor.

### Offline timing

[ride_bench.cpp](../tools/gameplay_tests/ride_bench.cpp) measures prediction through FLOW selection on a straight road, with an empty street and with 36 vehicles. It checks for a stable feasible selection, warms up 20 times and reports medians of 301 iterations. To repeat:

```powershell
python -c "from tools.gameplay_tests.ride_planner import build_planner; print(build_planner('ride_bench'))"
./build/gameplay-tests/ride_bench/ride_bench.exe
```

Median of five alternating runs on one Windows PC (optimized i686; same benchmark linked to `fa6668a` for comparison):

| Actors | Prior total | Blood branch total | Time saved | Selected index / trials |
| --- | ---: | ---: | ---: | ---: |
| 0 | 1,401 µs | 961 µs | 31% | 0 / 35 |
| 36 | 3,626 µs | 2,847 µs | 21% | 0 / 45 |

The benchmark fixes the request at 18 m/s for comparisons. Pass `--default-speed` to measure the current normal pace. A second set of five alternating runs compared `1d7b960` to the parallel planner on an 8-logical-processor Windows PC. Totals fell from 960 to 488 µs (1.97×) with no traffic and 2,785 to 1,266 µs (2.20×) with 36 cars. Both kept the same counts and selected indices. These are synthetic planning times, not FPS or guarantees about traffic in the game. They include native and Blood changes.

## Planner architecture

### One control tick

[StepPlanner](../modpack/mods/self-driving/planner_runtime.cpp) runs synchronously. On a
tick between replans it can use the current car pose and the last snapshot's obstacle
boxes to detect a mode change. Only a replan samples the whole scene. The default
replan interval is 75 ms.

[Batch execution](../modpack/mods/self-driving/planner_batch.h) uses the caller and up to three Windows pool workers for independent vehicle forecasts, leader passes, path rollouts and collision checks. Small batches run inline. Each pass joins before its results are consumed or the mod can unload. Workers read only owned snapshots, never GTA memory. They write distinct slots, keeping the candidate order stable. Only trials with identical timestamps share a frozen traffic forecast; contact allowances and hit costs are private to each trial.

```mermaid
flowchart TD
    Live["NPC ride or driver-seat AI<br/>TickLivePlannerDriver"] --> Adapter["StepLivePlanner<br/>Read car state, supply GPS route and world sampler"]
    Adapter --> Due{"StepPlanner<br/>Replan now?"}
    Due -->|Yes · 75 ms or earlier| Sample["SampleWorld<br/>Road, vehicles, people and solids"]
    Sample --> Observe["DrivingSupervisor.Observe<br/>Track actors and update obstacles"]
    Observe --> Predict["PredictWorld<br/>Forecast vehicles and pedestrians"]
    History[("Up to 5 past snapshots")] --> Predict
    Predict --> Plan["DrivingSupervisor.Plan<br/>Choose a maneuver and trajectory"]
    Plan -->|Replace| Cache[("DrivingPlan")]
    Due -->|No · reuse| Cache
    Cache --> Valid{"Output valid?"}
    Valid -->|Yes| Follow["FollowPlan<br/>Track the path or brake if expired"]
    Valid -->|No| Brake["Hold brakes<br/>Clear follower state"]
    Follow --> Apply["setControlOverride<br/>Steering, gas, brake and handbrake"]
    Brake --> Apply
    classDef fresh fill:#ddf4ef,stroke:#167565,color:#103e36
    classDef retained fill:#e5edff,stroke:#4068ae,color:#183a72
    classDef stop fill:#ffede1,stroke:#aa5021,color:#73330f
    class Sample,Observe,Predict,Plan fresh
    class History,Cache retained
    class Brake stop
```

The first tick, a forced refresh, a route or pace change, a clock reset, or a transition
detected by `NeedsReplan` can trigger a fresh plan. Committing a new route resets the
supervisor (including jam timers), prediction history and follower in both live driving and
replay. Trimming a preview keeps the current route revision. [The live driver](../modpack/mods/self-driving/planner_driver.cpp)
applies the controls while the AI drives. During a recorded player takeover, it keeps
planning for comparison and records the player's inputs without applying the override.

### What the supervisor uses to choose a plan

[StepPlanner](../modpack/mods/self-driving/planner_runtime.cpp) passes six inputs to
`DrivingSupervisor::Plan`: the world snapshot, traffic prediction, path settings,
trajectory settings, vehicle physics and an optional previous plan. The supervisor
also remembers the current mode, recent progress and a manoeuvre under way across ticks.

```mermaid
flowchart TD
    World["WorldSnapshot<br/>Pose, speed, throttle, time<br/>Route, obstacles and actors"] --> Supervisor["DrivingSupervisor.Plan"]
    Forecast["WorldPrediction<br/>Forecast positions of<br/>vehicles and pedestrians"] --> Supervisor
    Setup["Path and trajectory settings<br/>Vehicle physics<br/>Previous plan if reusable"] --> Supervisor
    Memory[("Current mode, lost motion<br/>Manoeuvre and jam time")] --> Supervisor
    Supervisor --> Sense["ArbiterSensors<br/>Motion and vehicle gap<br/>Front clearance<br/>Reverse permission"]
    Sense --> Jam{"Persistent jam?"}
    Jam -->|Yes| Push["PlanPush<br/>Try either gear"]
    Jam -->|No| Way{"Manoeuvre under way,<br/>or route behind the car?"}
    Way -->|Yes| Turn["Manoeuvre.Plan<br/>Search, then drive the path"]
    Way -->|No| Trials["Run forward trials as needed"]
    Push -->|No valid push| Way
    Trials --> Flow["FlowDiagnostics<br/>Viable path and heading error"]
    Trials --> Crawl["ThreadDiagnostics<br/>Clear arc length and side exit"]
    Flow --> Mode["DrivingArbiter<br/>Select FLOW or THREAD"]
    Crawl --> Mode
    Sense --> Mode
    Mode -->|Stuck| Turn
    Mode -->|Plan for selected mode| Output["DrivingPlan"]
    Turn --> Output
    Push -->|Valid push takes priority| Output
    classDef evidence fill:#ddf4ef,stroke:#167565,color:#103e36
    classDef retained fill:#e5edff,stroke:#4068ae,color:#183a72
    classDef priority fill:#ffede1,stroke:#aa5021,color:#73330f
    class Sense,Flow,Crawl evidence
    class Memory,Output retained
    class Jam,Push,Way,Turn priority
```

The arrows show data dependencies. The [supervisor](../modpack/mods/self-driving/driving_arbiter.cpp)
checks for a push first, then for a manoeuvre. Either one skips the normal mode decision.
These [signals](../modpack/mods/self-driving/arbiter_sensors.h) guide the decision:

| Signal | How it affects the choice |
| --- | --- |
| Motion and time | Compare measured speed with expected creep from throttle. Below 0.8 m/s, more than 0.8 m of missed forward travel counts as stuck. |
| [Nearby obstacles](../modpack/mods/self-driving/arbiter_sensors.cpp) | Fixed objects and parked cars limit forward clearance. A gap under 0.3 m to a vehicle counts as contact for the jam check. |
| FLOW trial | Any feasible non-stop candidate traveling over 12 m and ending above 0.25 m/s establishes viability. Returning from THREAD also requires over 18 m clear and less than 25° of heading error. |
| Forward escape | Seven steering probes test for an arc beyond 2.5 m and a way around an angled car. A simulated crawl can overturn the geometric result. Waiting for moving traffic alone does not establish a fixed blockage. |
| Recovery state | The supervisor tracks time near one spot and where the last search found no way. Reverse requires complete obstacle data and enabled static checks and recovery. |

For example, at 3 m/s with 10 m clear, the supervisor can skip the FLOW trial and
choose THREAD. With 20 m clear, THREAD still needs a fresh viable FLOW trial and
good alignment before handing back. Trajectory costs rank options within a trial;
the supervisor does not pick the lowest cost across all modes.

### How a replan produces a trajectory

The [supervisor](../modpack/mods/self-driving/driving_arbiter.cpp) can try several maneuvers
in one replan. It uses the results of forward trials to decide which mode to commit to.

```mermaid
flowchart TD
    Inputs["World snapshot + prediction<br/>Vehicle handling and nearby clearance"]
    Inputs --> Flow["FLOW · PlanDriving<br/>Local paths × speed profiles<br/>Previous inputs or steering fan"]
    Inputs --> Thread["THREAD · PlanThread<br/>Slow paths, steering fan<br/>or short forward moves"]
    Inputs --> Recovery["MANOEUVRE or push<br/>Manoeuvre.Plan or PlanPush<br/>Searched path or short pushes"]
    Flow --> Roll["Simulate each candidate with the two-axle model"]
    Thread --> Roll
    Recovery --> Roll
    Roll --> Check["EvaluateTrajectories<br/>Check feasibility and score each rollout"]
    Check --> Select["Select by rank and cost"]
    Select --> Result["DrivingPlan<br/>Candidates, selected index, status and gear"]
    classDef mode fill:#ddf4ef,stroke:#167565,color:#103e36
    classDef result fill:#e5edff,stroke:#4068ae,color:#183a72
    class Flow,Thread,Recovery mode
    class Result result
```

[Evaluation](../modpack/mods/self-driving/trajectory_planning.cpp) calls [Blood scoring and selection](../modpack/mods/self-driving/blood/score.blood) and can retain a minimum-violation
candidate for diagnostics. [DrivingPlan::Output](../modpack/mods/self-driving/trajectory_planning.h)
requires both `FeasibleOptimal` status and a selected candidate that passes the hard checks.

### Cruise and tight gaps

The normal target is 25 m/s (90 km/h). Increasing the old 18 m/s target also raised the slow trial from 6.3 to 8.75 m/s, which made `fan-at-speed` stop instead of turning towards the opening. The [speed family](../modpack/mods/self-driving/blood/pipeline.blood) now caps that trial at 7 m/s unless there is already a separate low-speed roll-through. The curve, stopping and grip limits still apply. In the 120 m straight-road simulator test, starting at 12 m/s, the new default reached the arrival radius at 4.60 s instead of 5.80 s and stopped in lane. This is not a prediction of city travel time.

### Scoring

Both cutoff modes score tracking error and skidding independently of `ComfortWeight`. The tracking
cost adds 0.10 times the squared peak error in metres up to the cutoff and 3 times the fraction
of axle substeps spent skidding or locked above 0.5 m/s. For example, 2 m of error costs 0.40
and skidding for 20% of the rollout costs 0.60. In offline simulation, `trajectory.wTracking`
and `trajectory.wSkid` set these weights. With `HardTrackingCutoff=0`, each metre beyond the
cutoff adds a further 0.10.

## Driving modes

The live driver and `ride_sim` share a synchronous `DrivingSupervisor`. It samples the current
ego pose and throttle each tick and reuses the latest snapshot's collision boxes between replans.
A mode change requests a fresh world and plan immediately. A stationary car without a driver
counts as a fixed obstacle. So does one with a driver that stays within 0.5 m of its anchor for 1.5 s, or 5 s if
it faces our way and may be queueing. Leaving the snapshot discards its track.

```mermaid
flowchart TD
    Flow(["FLOW · Follow the route"]) -->|Slow and blocked| Crawl(["THREAD · Crawl at up to 5 m/s"])
    Crawl -->|Clear, aligned and viable| Flow
    Flow -->|Stuck, or route behind| Turn(["MANOEUVRE · Drive a searched path"])
    Crawl -->|Stuck, or route behind| Turn
    Turn -->|On the lane, or no way| Flow
    classDef forward fill:#ddf4ef,stroke:#167565,color:#103e36
    classDef retreat fill:#ffede1,stroke:#aa5021,color:#73330f
    class Flow,Crawl forward
    class Turn retreat
```

`DrivingArbiter` chooses between FLOW and THREAD and reports when neither can move the car.
`DrivingSupervisor` then starts a manoeuvre. In a persistent jam, a
[push](../modpack/mods/self-driving/push_planner.cpp) takes priority over any mode.

- **FLOW** runs the forward lattice. If that only offers stopping, it also tries the steering fan, as long as
  the turn stays near the route or the car is already across it. Below 5 m/s a blocked plan or less than 12 m of clear
  corridor switches to **THREAD**. A viable FLOW rollout must travel more than 12 m and
  still be moving at the end.
- **THREAD** caps speed at 5 m/s, uses a 0.12 m car margin and tries a forward steering fan
  when the lattice cannot produce a departure. It checks FLOW again with more than 18 m
  clear. Its low lane cost only applies within 5 m of the
  lane, so it steers back from further out. Handback requires a fresh viable rollout and less than 25° of heading error.
  After a failed check it waits for a metre of displacement or a new opening before probing again.
- **MANOEUVRE** starts below 0.8 m/s if no forward arc clears 2.5 m, an opposing or sideways stopped vehicle blocks
  a lateral bypass, or more than 0.8 m of commanded creep goes unfulfilled. Only throttle above 25% counts; moving
  above 1.5 m/s clears it. It also starts below 12 m/s when the route leads back for the next 15 m.

Collision boxes are cruder than the real shapes, so a stopped car often starts inside a margin or touching
something. In every mode it may then leave or slide along the obstacle, but the gap may not shrink by more
than a centimetre. Once clear, the normal margin applies again. A static box the car appears to be more than
half a metre inside is ignored, because it cannot match the real shape. Parked vehicles get no drift allowance
in THREAD. When the car is standing and fixed
obstacles reject every THREAD departure, that counts as a deadlock; waiting for moving traffic
does not. `ask-for-ride/reverse-out` forces a live retreat.

### Manoeuvres

[`SearchManoeuvre`](../modpack/mods/self-driving/manoeuvre_search.cpp) is a Hybrid A*: it tries forward and reverse
arcs of 0.8 m within 90 m of the car until one ends on a lane of the route, facing along it with 10 m free ahead.
It avoids scenery, parked and slow cars and standing people by 0.2 m. It uses the scenery the car has already
driven past, not only the 60 m view. In the game it runs on its own thread while the car stands; replays search at
once and wait 100 ms, so they give the same result every time.

[`Manoeuvre`](../modpack/mods/self-driving/manoeuvre_planner.cpp) then drives that path to its end, at up to 6 m/s in
either gear. Every replan only checks it:

- **Someone in the way:** stop at the last safe point and wait. If standing is no safer than going, drive on, but
  never into a person. After 4 s, search again.
- **New scenery in the way, more than 1 m off the path, or throttle without movement:** search again, at most four
  times.
- **New GPS route:** keep going while the destination stays within 15 m.
- **No way out:** go back to FLOW and THREAD, and search again after 2 s or 2 m.

Steps of 0.36 to 0.40 m count as walls at first. Only when there is no other way does a second search allow
them, for example in the park at (-1582, 750), which a 0.367 m step closes on all sides.

THREAD still drives each fan path up to 0.35 m from the obstacle when it has no room for a full crawl.

### Pushing

When there is no way out, the car pushes: after 3 s within 3 m of one spot if it is touching a vehicle (under
0.3 m), or after 10 s if vehicles only box it in, because those are mostly queueing. It drives short legs forward and
back at up to full lock, straight through vehicles if need be. The throttle rises to full over 1.5 s. A leg ends
after 1.5 m or 4 s, all legs turn the nose the same way, and after four legs normal planning gets another try. It
never pushes people or a player's vehicle. `self-driving/boxed-in` covers this in the game.

Manoeuvres and pushes require `HardStaticObstacles=1` and a complete static-object query. The follower projects the
vehicle and trajectory onto the rear axle, brakes before changing direction and compensates for grade and drag in
either gear. `ask-for-ride/reverse-out` forces a live retreat. In offline simulation, set
`trajectory.reverseOnStaticStall` to `false` to compare against forward-only recovery.

## Collisions

Each actor hit is charged once, at its worst moment, whatever the length of the trajectory. The charge rises
with closing speed and depth. When choosing among trajectories that pass the hard checks:

1. A path that clears everyone comes first, including one that needs slowing or swerving.
2. If a pedestrian blocks our own lane and no path keeps moving clear of them, the car drives on. The
   charge favours a low impact speed. It never leaves its lane to go through someone.
3. The car hits a vehicle or a co-op player on foot only if every option does, including stopping.

Stopping behind a queue still competes on cost with driving round it. A manoeuvre never drives into a person; only a [push](#driving-modes) may touch a vehicle.

## Speed and braking

The planner works backwards from each bend, reducing available braking as cornering uses more
grip. It applies the slope contribution separately. The approach assumes normal braking
(9.5 m/s² live) so that extra braking capacity stays in reserve. When the car is already too fast
for the bend, `Cruise`, `Moderate` and `Slow` can request up to 12 m/s². A lower requested speed on a
straight road does not trigger this correction. `Follow` and stop profiles retain their own limits.
In offline simulation, `trajectory.cornerBrakeMps2` caps the correction.

The follower uses measured vehicle pitch for braking. The axle model projects gravity along the slope
and back into the horizontal plane used for speed and distance. Downhill braking reserves additional
pedal travel to counter gravity.

## Vehicle and collision data

Steep collision triangles become upright boxes along their contour lines. A curb on a slope is split along its
length, so each piece has its local height. Objects keep their exact axes, so a raised crossing barrier stands up.

What the car drives over depends on the wall, not on the planned height of the car, which can be off by a metre on hills:

- [`MeasureSides`](../modpack/mods/self-driving/scenery.h) looks up the ground on both sides of each part of a building
  once, for at most 1 ms per replan and first where the car will be soon.
- **Up to 0.36 m above the ground on every side:** driven over. That covers road curbs (up to 0.356 m) and supports
  buried under the road, such as model 10754 at (-1830, -40).
- **Higher on one side only**, such as a retaining wall: solid from below, and open for a car on the high side.
- **Higher on both sides, not measured yet, or a movable object:** solid if it reaches 0.45 m above the bottom of the
  car's collision box, which is about 0.1 m below the road.

There is no cost for driving over something: a part is either solid or free. A 5 cm edge, a 35 cm curb and the drop
from the high side of a retaining wall all count the same. Only the lane cost keeps the car off curbs. Nothing checks
how deep a drop is, although `lowSideM` holds the depth for measured walls; cliffs without a wall have no such data.

The 0.36 m limit is tight. A [manoeuvre](#manoeuvres) may climb up to 0.40 m when nothing else leads out.

`SceneryMemory` keeps scenery with these heights until it is 100 m behind, also across a new route. Something missing
within 50 m has moved or broken and is forgotten. Driving still plans on the 60 m view; the memory saves reading
the same models again and shows manoeuvres the way back out of a dead end.

Models without collision data are ignored, as GTA ignores them. Vehicle collision boxes are read from `CEntity::GetColModel`; buildings use their collision solids
instead of broad model-wide bounds. The two-axle model reads each vehicle's converted handling data,
including brake strength and bias, traction, drag, driven axles and gear table. The planner and follower
use the current gear and, for automobiles and monster trucks, the transmission's inertia values.
The Admiral calibration still supplies the base grip scale, yaw response, coasting loss and fallback
parameters when data is missing. Wheelbase and rear axle position are estimated from the collision box.
Steep slopes, unexpected traffic and collisions can still cause prediction errors.

Paths come from the local lattice (`GenerateLocalPaths`). THREAD also uses the steering fan
(`GeneratePaths`). Every candidate is rolled out with the [axle model](self-driving-physics.md).
