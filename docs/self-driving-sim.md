# Self-driving simulator architecture

[Run the tests](blood-testing.md) with `python tools/test.py --blood`. There are two ways to supply a world:

- **Generated:** `blood test` discovers and seeds [planner_tests.blood](../modpack/tests/driving_host/planner_tests.blood). Each test runs its body in [cases.blood](../modpack/tests/driving/cases.blood) with a fresh MT19937 stream. [Generators](../modpack/tests/driving/generate.blood) build roads and actors; [sim.blood](../modpack/tests/driving/sim.blood) advances traffic every 40 ms, audits the resulting pose in double precision and applies the case's stopping rules. [Planner.cpp](../modpack/tests/driving/Planner.cpp) adapts the real planner, route projection and axle physics. The [runner](../modpack/tests/driving/Runner.cpp) runs independent seeds in parallel and joins before reporting the earliest failure. Single decisions use the same generator and borrow planner samples without copying them.
- **Recorded:** [clock.blood](../tools/gameplay_tests/simulator/clock.blood) selects the tick, route, settings, observation interval, arrival and last pose. [traffic.blood](../tools/gameplay_tests/simulator/traffic.blood) computes yielding, spawn clearance and box gaps using the recorded dimensions. The C++ adapter reads the packet, interpolates the tracks, builds snapshots, calls the planner and axle model and writes the result. The remaining sections describe this path.

The recording supplies the starting car and its surroundings. From the first tick
onward, the [shared planner](self-driving-planner.md) drives the car and the
[two-axle model](self-driving-physics.md) computes its next state. No running game
is required. See [running a simulation](self-driving-tools.md#closed-loop-offline-driving)
for commands and viewer controls.

## 1. From recording to results

```mermaid
flowchart TD
    Ride["F6 · .ride file<br/>Import with ride_incidents"] --> Read["Recording.snapshots<br/>Join frames, routes, models and solids"]
    Probe["Test probe · --record-world<br/>Full-tick capture"] --> Read
    Read --> Run["ride_sim.py · run_simulation<br/>Choose start, route and settings"]
    Options["Mode, predictor and overrides"] --> Run
    Run --> Packet["RidePacket · binary stdin<br/>Initial car, goal, route, solids,<br/>traffic timeline and settings"]
    Packet --> Native["ride_sim.cpp · RunSimulation<br/>Run one mode to completion"]
    Native <--> Blood["clock.blood · traffic.blood<br/>Tick, arrival, yielding and clearance"]
    Native -->|Binary stdout| Result["Python · SimResult<br/>Steps, geometry and metrics"]
    Result --> Report["ride_sim CLI<br/>Summary and optional JSON"]
    Result --> Viewer["sim_overlay → ride_world<br/>Standalone HTML playback"]
    classDef recorded fill:#e5edff,stroke:#4068ae,color:#183a72
    classDef computed fill:#ddf4ef,stroke:#167565,color:#103e36
    class Ride,Probe,Read recorded
    class Run,Native,Result computed
```

The CLI and viewer exporter both call [run_simulation](../tools/gameplay_tests/ride_sim.py).
Python starts one native process per run and mode. [RidePacket](../tools/gameplay_tests/ride_packet.py)
and [RideReader](../tools/gameplay_tests/ride_packet.h) exchange the inputs. The
[Python settings schedule](../tools/gameplay_tests/ride_planner.py) and
[native reader](../tools/gameplay_tests/ride_planner.h) share the
[override fields](../tools/gameplay_tests/ride_config.inc). The exported viewer plays
precomputed frames; changing the displayed mode selects another saved result.

## 2. What goes into a simulated snapshot?

```mermaid
flowchart LR
    Start["First observation<br/>Pose and handling"] -->|Once| State["Simulated car<br/>AxleState and last controls"]
    GPS["Recorded routes and targets"] --> Road["Project car onto current route<br/>Check deck, preview and grade"]
    Tracks["Traffic and coverage"] --> Actors["Interpolate actor tracks<br/>Apply yielding if enabled"]
    Solids["Pooled static geometry"] --> Nearby["Query around the car<br/>75 m plus object radius"]
    State --> World["WorldSnapshot<br/>Car, road, actors,<br/>solids, coverage<br/>and clock"]
    Road --> World
    Actors --> World
    Nearby --> World
    classDef recorded fill:#e5edff,stroke:#4068ae,color:#183a72
    classDef computed fill:#ddf4ef,stroke:#167565,color:#103e36
    class Start,GPS,Tracks,Solids recorded
    class State,Road,Actors,Nearby,World computed
```

[RunSimulation](../tools/gameplay_tests/ride_sim.cpp) indexes vehicle tracks by handle
and pools static objects across the selected observations. It copies coverage from the
nearest recorded frame. A saturated object scan can therefore disable automatic reverse.
Pedestrians follow recorded timing in all modes.

| Mode | Traffic replay | Simulated car |
| --- | --- | --- |
| `raw` | Interpolate recorded tracks at the simulation clock. | Nominal handling |
| `reactive` | Following cars can slow along their tracks. Delay a spawn if the simulated car occupies it. | Nominal handling |
| `perturbed` | Same yielding and spawn rules as `reactive`. | 80% grip and engine thrust; the planner still assumes nominal handling |

The simulator supplies the **current** actors to `StepPlanner`. The planner forecasts
their future motion from its snapshot history. Recorded future positions drive traffic
replay, while the planner makes its own predictions.

## 3. One closed-loop tick

```mermaid
flowchart TD
    World["Build WorldSnapshot<br/>Recorded control clock"] --> Goal{"Inside arrival radius<br/>or already arrived?"}
    World --> Audit["Independent contact audit<br/>Measure gaps at the current pose"]
    Goal -->|No| Planner["StepPlanner · shared with GTA<br/>Apply pace and settings<br/>Replan if due, follow or brake"]
    Goal -->|Yes| Brake["Reset planner and brake"]
    Planner --> Step["Save StepOutput<br/>Pose, controls, plan and contacts"]
    Brake --> Step
    Audit --> Step
    Step --> Done{"Time limit or<br/>stopped after arrival?"}
    Done -->|Yes| Return["Return recorded steps and result"]
    Done -->|No| Physics["SimulateAxles<br/>Apply controls for one step"]
    Physics -->|New motion, gear and inertia| World
    classDef computed fill:#ddf4ef,stroke:#167565,color:#103e36
    classDef recorded fill:#e5edff,stroke:#4068ae,color:#183a72
    classDef audit fill:#ffede1,stroke:#aa5021,color:#73330f
    class World,Planner,Physics computed
    class Step,Return recorded
    class Audit,Brake audit
```

The simulator builds a world every tick. [StepPlanner](../modpack/mods/self-driving/planner_runtime.cpp)
uses its world sampler when replanning and retains the plan, supervisor, follower and
prediction history between ticks. Each output pairs the **current pose** with the
command that will move it to the next tick.

- **Clock:** Downtown supplies every game tick. Imported rides supply control timestamps
  and replan times from `decisions.jsonl`. Gaps over 100 ms are subdivided. The
  simulator uses the median interval after capture ends and falls back to 40 ms if
  control timing is unavailable. `--step-ms 40` forces the previous fixed clock.
- **Routes:** each new route revision replaces the preview and resets the supervisor,
  jam timers, prediction history and follower. Trimming passed nodes keeps that state.
  Recorded gaps in GPS geometry remove the preview until a route is available again.
- **Height:** the car starts at its recorded elevation and follows the grade along its
  simulated displacement. The live and offline planners share the 3.5 m deck check.
  A rejected match leaves the car at its current elevation. The model has no ground
  mesh, suspension or free fall.
- **Contact audit:** static objects count as in the planner: by their height above the ground if measured, otherwise from
  45 cm above the vehicle bottom.
  An overlap deeper than 5 cm counts as contact. The audit
  observes the simulated pose independently of the planner's collision predictions.
  It applies no collision forces. After the recording ends, only static geometry remains.

## Which tool supplies the next pose?

| View | Next car pose | Question it answers |
| --- | --- | --- |
| Recorded live decision | Recorded observation | What did GTA and the live driver do? |
| [Offline planner](../tools/gameplay_tests/ride_trajectories.cpp) | Recorded observation, with decisions recomputed | What would the planner choose in that scene? |
| [Closed-loop simulation](../tools/gameplay_tests/ride_sim.cpp) | `SimulateAxles` using the new controls | Where would those decisions take the car over time? |
