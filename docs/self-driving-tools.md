# Self-driving tools

Record rides, replay them offline and inspect the planner. See the [simulator architecture](self-driving-sim.md)
for the replay loop and the [planner](self-driving-planner.md) for how decisions are made.

## Capture and replay rides

Leave `DebugLogging=0` and press **F6** in the car or on foot.
The game confirms `DRIVE LOG ON`, and `REC` appears when the planner starts
driving. Recording stays armed until you press **F6** again. Each trip gets its own file, ending
at arrival or exit. Press F6 during a trip to start recording at the next replan.
Change `[Keys] DebugLoggingKey=F6` in `SelfDriving.ini` to rebind the shortcut, or use `OFF` to disable it.
The shortcut leaves the INI unchanged. `DebugLogging=1` arms recording at startup.

When you take over your own car, the same file continues for 10 seconds. The planner keeps
planning without steering, so each frame holds its plan next to what you did. The importer marks those
ticks with `takeover`: `shortcut` when you pressed **I** (you disliked the driving), `manual_input` when you steered or used
the pedals. They carry `override_accepted: false`, and calibration skips them.

Each file in `%TEMP%\SelfDriving` contains every planner replan and the intervening control
ticks, including cruising and stops in traffic. Changing the destination keeps the same file.
While pulled over or waiting for a waypoint, the planner is idle. Recording resumes in the
same file, and physics replay skips the gap. A size-limit or write error stops recording
and displays a warning. Slow storage can cause a hitch. Old recordings remain until removed.

For automated waypoint and Downtown tests, add `--record-ride` to `--planner` to capture
the drive. To limit disk usage, import only the latest file:

```powershell
python tools/test.py ask-for-ride/downtown-junction --game --planner --record-ride --instance dist/ride-incidents/instance
$log = Get-ChildItem "$env:TEMP\SelfDriving\*.ride" | Sort-Object LastWriteTime | Select-Object -Last 1
python -m tools.gameplay_tests.ride_incidents $log.FullName --view
```

The importer accepts individual files or folders, including legacy slowdown clips, and defaults to `%TEMP%\SelfDriving`.
Recordings made before the mods were split are in `%TEMP%\AskForRide`; pass that folder to import them.
It creates `build/ride-incidents/<case>/` for each file. `--view` adds a standalone `paths.html`.
To browse all imported cases together or try another speed in one case:

```powershell
python -m tools.gameplay_tests.ride_world build/ride-incidents --all
$case = (Get-ChildItem build/ride-incidents -Directory | Sort-Object Name | Select-Object -Last 1).FullName
python -m tools.gameplay_tests.ride_sim $case --modes raw reactive --output build/baseline.json
python -m tools.gameplay_tests.ride_sim $case --modes raw reactive --speed 26 --output build/faster.json
python -m tools.gameplay_tests.ride_physics $case --instance dist/ride-incidents/instance
python -m tools.gameplay_tests.ride_physics $case --instance dist/ride-incidents/instance --route-grade
```

`RIDELOGA` (version 10) adds `StaticBufferWeight` and each vehicle's player-driver flag.
`RIDELOGB` (version 11) has the same layout and marks that a player driver's steering command reaches the wheels in full.
`RIDELOGC` (version 12) adds the height of each solid part above the ground on its lowest and highest side. For older
recordings, `python -m tools.gameplay_tests.ride_ground <case or clip> --instance <instance>` works them out from the game
files. Without them the replay uses the old 45 cm rule.
For older files with the player driving, `ride_physics` narrows the recorded commands as GTA did. The simulator steers in
full unless given `--steering-cut`.
Files before version 10 use the configured default weight and assume no player drivers. The importer
can still read versions 1–9. `RIDELOG9` added the handling profile, gear and inertia.
For older cases, `--instance` reconstructs
handling from `vehicles.ide` and `handling.cfg`; replay infers an unknown gear from speed and assumes
settled acceleration smoothing. On GTA 1.0 US, `0x6D0460` computes forward gear thresholds with a
zeroed reverse slot, then fills reverse at `0x6D0518`. A shift skips inertia updates for that tick
(`0x6D069B`). `0x6A5159` checks the vehicle's neutral NPC handling flag before applying bias.

Incident replay applies each accepted command in `decisions.jsonl` until the next command or snapshot.
If the bridge refused an override in an interval, it falls back to the observed end controls.
Motion observations remain sparse. The default holds the starting grade; `--route-grade` samples
the GPS preview available at each rollout's start. Neither mode simulates collision response.

- `timeline.txt` reports time relative to the speed trigger, controls, rejection counts and the most
  common first conflicting actor. A feasible alternative travelling at least 0.5 m farther is compared
  by total cost and largest additional penalty. Travel distance can include lateral movement.
- **Trajectory planning → Recorded live decision** opens on the strongest brake command at a replan
  within 2 seconds before the trigger, or on the trigger itself. A brake hold means the fallback was
  withheld. Select a rejected trajectory to inspect its violations. For a tracked dynamic conflict,
  the dashed white line joins the forecast position (orange) and interpolated observation (green)
  at the first predicted conflict. A large miss warrants investigation; traffic can react to the ride.
- `decisions.jsonl` has one record per replan. `selected` is the planner's index, including any
  withheld fallback. `ticks` contains planned controls, wall-ray ranges, final commands and bridge
  acceptance. `guard` is always `none` unless the recording predates removal of the wall guard. Candidate samples are `[seconds,x,y,z,heading,speed,acceleration,curvature,steer,gas,brake,distance]`.
  Forecast samples are `[seconds,x,y,z,heading,speed,sigmaLong,sigmaLat,sigmaHeading]` in SI units.
  Conflict errors require a continuous same-model track through the forecast time.
- **Closed-loop sim** starts from the first observation. Use `--start-frame N` in `ride_sim` to
  start closer to a problem, `--config-json` to override weights, or `--prediction-model` to compare
   predictors. Incident simulations use recorded settings, control ticks, replans and route revisions.
   `--step-ms 40` forces a fixed clock and rounds replans to the nearest tick. Compare reduction in straight-line
  distance to the pin, seconds stopped and contacts within the clip. Missing initial GPS geometry
  prevents closed-loop simulation. The simulator starts without earlier plan history and cannot resample
   GTA wall sensors, compute new GPS routes or reproduce the full GTA physics response. Use the recorded
  decision view to establish what actually happened.

### Incident tests

`modpack/tests/test_ride_encounters.py` replays recorded incidents with the shipped settings and the target
speed of the recording. Contacts, wide exits, getting stuck and turning round are driven in the simulator from
several starts, and all of them must pass. Incidents that the simulator does not repeat reliably are checked
one replan at a time against where the other car really went. The clips are in `modpack/tests/ride_clips`; set
`RIDE_CLIPS` to a folder to try clips that are not committed. Tests without a clip are skipped:

```powershell
python -m unittest modpack.tests.test_ride_encounters
```

Known failures are listed in `BROKEN` and reported as expected failures. When a planner change fixes one, the
run reports an unexpected success: remove it from `BROKEN` in the same change. To see why a clip fails, remove it
temporarily; the message names the start, the time and the car. The measurements are in `ride_checks.py`.

### Generated worlds

`modpack/tests/SelfDrivingProperties.h` generates roads, traffic and scenery from a seed and checks rules that
must hold in all of them. Some rules judge a single decision, such as "one more obstacle cannot make a motion
more acceptable". `journey` drives the shipped `StepPlanner` in the simulator and must arrive without contact,
judged with its own collision geometry. The route is fixed: there is no GPS to plan a new one.

```powershell
python tools/test.py --properties self-driving
python tools/test.py --properties self-driving/journey --seed 5000 --trials 1000
python -m unittest -v modpack.tests.test_planner_properties
```

The last command runs the known planner bugs as expected failures:

| Case | What goes wrong | Cause |
| --- | --- | --- |
| `bug-hill-scenery` | Hits low solids on hills | `Sampler::Append` draws a long connection as a straight line in height, up to 1.5 m off the road, so the solid seems to pass under or over the car |
| `bug-moving-scenery` | Hits solids moving faster than 0.25 m/s | `ExtractStaticBoxes` skips them and the prediction has no actors for them |
| `bug-crossing-traffic` | Clips crossing cars, mostly by 5-35 cm | `EvaluateTrajectories` compares car boxes only every 0.1 s |
| `bug-boxed-in` | Waits for ever between parked cars 0.31-0.65 m away | `WatchJam` calls it a jam below 0.3 m or after two retreats, while THREAD keeps choosing nudges that do not move |
| `bug-beside-the-route` | Drives along 32-38 m right of the route and never joins it | THREAD does not value the lane enough to return, and the GPS plans a new route only beyond 40 m |
Trial fixes confirmed the causes. Failures in seeds 0-399, before and after each one:

| Case | Shipped | Trial fix | Change tried |
| --- | --- | --- | --- |
| `bug-hill-scenery` | 94 | 28 | Take the height of paths from the road |
| `bug-moving-scenery` | 340 | 42 | Treat moving solids as standing still |
| `bug-crossing-traffic` | 28 | 0 | Compare car boxes at five more moments between samples |
| `bug-boxed-in` | 118 | 32 | Call it a jam when both gaps are below 0.7 m |
| `bug-beside-the-route` | 104 | 0 | Raise THREAD's `wLane` to at least 2.5 |

None of them changed the result of an incident test, alone (the first, third and last) or all together.

Generated worlds add to the unit tests and do not replace them. Of 117 random one-line faults in the planner,
the unit tests noticed 48, the generated checks 12 and both together 51.
## Inspecting a trajectory

`python -m tools.gameplay_tests.ride_trajectories <case> --frame 30` replays the
observations through frame 30. Like **Trajectory planning → Offline planner** in
the viewer, it calls `StepPlanner` once per recorded snapshot and shows the
supervisor mode (FLOW, THREAD or UNSTICK). The next pose comes from the recording.
For imported rides both replay tools follow setting and pace changes in
`decisions.jsonl`, falling back to the trigger settings if that file is missing.
`--speed` overrides the desired speed throughout the replay.
In a corpus comparison, `--stride` samples the results while
every observation still updates the supervisor and prediction history.

## Closed-loop offline driving

Open `build/ask-for-ride.html` in Chrome and select **Closed-loop sim** on a Downtown recording.
For example, append `#run=44192564&view=sim&mode=reactive&frame=475` to inspect the junction at 19 s.
`frame` in this view is the simulation tick. Switching algorithms or traffic modes keeps the nearest
available time. The event menu jumps to the start of each contact, reverse maneuver and fallback,
the end of recorded traffic, goal entry and the final tick.

- Green shows the simulated Admiral and its last three seconds. Pink is the selected plan, including
  predicted footprints at half-second intervals. The dashed blue trace and blue car show the recorded
  driver at the same time. Orange vehicles and pink pedestrians come from the simulated world.
- The road strip reports hard violations on the selected fallback. A fallback means all candidates
  failed at least one check. A red strip means the independent contact audit found an overlap.
  The gaps are signed separating-axis distances between upright boxes, in metres; a dash means
  no nearby candidate was measured. Hover for actor IDs and solid model names.
- `reactive` replays each traffic car along its recorded track. A following driver can slow its
  track clock using the stopping bound `v*T + v²/(2*b) <= gap - standstillGap + leadSpeed²/(2*b)`
  with nonnegative usable gap. An occupied vehicle spawn is queued until clear. Cross traffic,
  oncoming traffic and pedestrians follow the recording. `raw` replays recorded timing without
  yielding or queuing. `perturbed` uses yielding replay with the simulated car's grip and engine
  thrust scaled to 80%; planning still assumes nominal physics.

Regenerate the combined viewer and run the three full-tick captures from the repository root:

```powershell
python -m tools.gameplay_tests.ride_world build/test-runs --all --output build/ask-for-ride.html
python -m tools.gameplay_tests.ride_sim build/test-runs/4419256403aa4ebc8f70fe3e850eea7d build/test-runs/570d7e18c56949a986ef9b1a45cc11f8 build/test-runs/fd55b3f6a9a14480bb3d4b299f279f5a --output build/ride-sim-eval.json
```

The simulator starts at the recorded position and integrates height changes along the GPS slope.
It rejects a deck more than 3.5 m above or below the car. Recorded gaps in road geometry
also remove the preview. The simulator cannot reproduce a fall from a bridge.
An incomplete route can be extended
with a complete GPS revision to the same pin at a shared directed link. Static COL geometry is
pooled across the recording. A model with zero upright parts contributes no obstacle; only missing
COL data falls back to aggregate bounds.

The game and simulator run the same driving code. `MakePlannerConfig` builds the settings and
`StepPlanner` makes each decision, including replan timing, prediction, planning, following and holding
the brakes without a plan. The simulator supplies the world, `SimulateAxles` moves the car and
the game is not involved.

Full-tick captures use the shipped settings. Imported rides use the settings and replan times they were
recorded with. `--hurry` selects the fast pace for full-tick captures. `--speed`
and JSON overrides apply across recorded changes. The benchmark JSON lists the
initial settings under `config_overrides` and later changes under `config_changes`.
`median_step_ms`, `route_changes` (frame numbers) and `route_unmatched_sec` describe
the replay clock and GPS coverage.

Arrival is first entry within 18 m of the actual pin, followed by braking. The audit includes
braking through rest and counts overlaps deeper than 5 cm. Static obstacles count as in the
[planner](self-driving-planner.md#vehicle-and-collision-data). `collision_events` combines consecutive
overlapping ticks, including rear contacts even if their classification changes. `clean_on_time`
requires arrival within 35 s for the junction or 120 s for Downtown traffic and zero audited
contacts. Diagnostic playback allows another 25 s before timeout. This offline measure differs
from the live benchmark's arrival, density, health and progress
requirements ([ambient traffic benchmarks](ask-for-ride.md#ambient-traffic-benchmarks)).

The measurements have limits: collisions have no physical response, actors can appear or disappear
as GTA streams them, and traffic capture is centered on the recorded car. The JSON reports time
outside the original vehicle and pedestrian capture radii and time past the last recording sample.
After that sample only static geometry remains. A clean replay cannot establish safety in missing
traffic. Timings depend on the machine; the simulated inputs and decisions do not use wall time.

### Overriding settings

The simulator accepts scalar numeric and boolean JSON overrides for `GenerationConfig` (`path`),
`PredictionConfig` (`prediction`), `TrajectoryConfig` (`trajectory`) and `FollowConfig` (`follow`).
Select the discrete prediction model with `--prediction-model` in the simulator CLI or
`--sim-prediction-model` when exporting the viewer. Custom keys are checked against the C++ config fields, and effective overrides are stored
in the benchmark JSON. The native tools and Python validator share the
[scalar field list](../tools/gameplay_tests/ride_config.inc). Use dotted keys
such as `uncertainty.vehParkedSigma` inside `prediction`.

```powershell
python -m tools.gameplay_tests.ride_sim build/test-runs/570d7e18c56949a986ef9b1a45cc11f8 --modes reactive --config-json build/my-settings.json
python -m tools.gameplay_tests.ride_world build/test-runs --all --sim-config-json build/my-settings.json --output build/ask-for-ride.html
```

### Comparing settings

One full drive is a poor way to compare settings: a tiny change can meet a different gap in
traffic and move the arrival time by many seconds. `ride_tune` cuts recordings into 15-second
windows and compares each named set of overrides with the current `SelfDriving.ini` on the
same windows:

```powershell
'{"wide": {"trajectory.wLane": 0.3}}' | Set-Content build/settings.json
python -m tools.gameplay_tests.ride_tune build/test-runs/<run_id> build/test-runs/<other_id> --settings build/settings.json --modes reactive perturbed
```

`perturbed` removes 20% of grip and thrust, so include it to catch gains that depend on the
simulated car.

Three columns describe weaving. All of them should be low, but only compare them between settings
on the same windows:

| Column | Meaning |
|---|---|
| `swap` | Quick left-right flips of the wheel per minute |
| `swing` | Sideways movements of 2 m or more per km, at 1 m/s or faster. An overtake counts as two: out and back. |
| `jump` | Replans per second that put the planned position 1.5 s ahead more than 1.5 m off the previous plan's path. A change of speed alone does not count. |

`swing` and `jump` leave out bends, turning round and driving off the route. `swing` also leaves out
lanes that shift or split. Each cached window result lists its swings with start, end and size in metres (+ right).

Keep some recordings out of the search and use them only to check the winner.

Then confirm it in the game. `--planner-settings` adds `[Planner]` lines to the test's INI
without changing the shipped one:

```powershell
"SpeedWeight=5.0" | Set-Content build/faster.ini
python tools/test.py ask-for-ride/downtown-traffic --game --planner-settings build/faster.ini
```

Alternate old and new settings over several rides, since live traffic differs each time.

## Recording the driving environment

Add `--record-world` to either Downtown case or `ask-for-ride/waypoint-ride-and-exit`. This enables the test probe for that request only, including in a reused process. It leaves the driver and the usual timeline in place. Example for the managed Ask for Ride instance:

```powershell
python tools/test.py ask-for-ride/downtown-junction --game --record-world --instance dist/ask-for-ride/instance
python tools/test.py ask-for-ride/downtown-traffic --game --record-world --instance dist/ask-for-ride/instance
python -m tools.gameplay_tests.ride_world build/test-runs/<run_id>
```

Open `world.html` in the run folder. Play or scrub the ride, step with the arrow keys, and hover for a model, handle and world coordinates. Arrows show one second of motion at the sampled velocity. Vehicle rectangles use the collision bounds and heading, ignoring tilt. The blue line is the radar GPS route; it can differ from the route cached by the driver. Yellow arrows show lane anchors on links touching the route. Playback uses the recorded times and does not simulate how traffic would respond to a different driver.

The probe samples every distinct game tick and saves `dt_s` (`game::TimeStep()/50`) alongside the integer game clock. Use the actual timestamps for derivatives. Positions are world XYZ in metres, headings in radians (zero north, positive left). A vehicle or pedestrian handle identifies a pool allocation within a run; keep the two pools separate and expire tracks after disappearance. No raw pointers are saved.

| File | Contents and joins |
|---|---|
| `world.jsonl` | One observation per line, `frame` starting at zero. `ego`, `vehicles` within 100 m horizontally and live on-foot `pedestrians` within 60 m have world velocity in m/s and angular velocity in rad/s. `speed_mps` is horizontal. `command` is the driver's output; `ego` records actual vehicle fields. The 60 m world query includes buildings (1), objects (4) and dummies (5) whose bounding spheres intersect the search sphere. Large terrain models can have origins well beyond 60 m. Check `collision` and `coverage.objects_at_capacity`. |
| `routes.jsonl` | Join by `route`. A new version records each change to the ordered GPS node list, including trimming. Take the first N nodes for shorter previews. The `gps_` fields describe the outgoing segment and include GPS defaults. A cleared waypoint has an empty list. |
| `roads.jsonl` | Join each route node by `id` (area in low 16 bits). Includes asset flags, traffic class hint and all connected `exits`, including side roads. Match `to` to the next node for the route segment. `navigation.lanes[].direction` is +1 along the exit or −1 against it. Lane centers are XY anchors; use node elevations for the road deck. |
| `models.jsonl`, `profiles.json` | First observed local collision box and live vehicle handling per model, then profiles keyed by model ID with IDE names, dimensions and DFF wheel positions. Wheelbase uses the front and rear wheel frames. `estimated_radius_m` uses wheelbase / tan(steering lock) for four-wheel models. Handling coefficients are engine values; actual braking and lateral limits require calibration. |
| `links.json` | Lookup for `autopilot_raw.link` and `next_link` by packed navigation address, including roads outside the route. These hints can be stale, particularly under direct physics control. Check proximity and motion before using them. |
| `solids.json` | Object collision proxies from the managed instance's COL2/3 models. Each part stores local XYZ center, three half extents and yaw. `heights` holds, per placed object, when its heights above the ground were measured and a low and high side for each part (-1 = unknown). Boxes, boxed spheres and steep faces are represented individually. For faces over 2 m high with more than 0.5 m of horizontal depth across the face, the extractor bounds each height band separately: 0.5 m bands over the top 2 m and up to 2 m below. Boxes follow the contour lines of the face, and a low face on a slope is split along its length. This keeps a cliff or curb from blocking the road beside it. Use `--refresh` to regenerate geometry for older probe recordings; this cannot recover entities missing from the original scan. |

`summary.json` includes `world_capture` counts and timing, missing GPS or bounds, full object buffers and disagreements between live GPS lane counts and asset geometry. The runner reads the managed instance's `gta3.img` and IDE files after the ride. `--refresh` on the viewer command rebuilds that metadata using the same instance path. The default viewer uses the extracted data offline.

Downtown replay builds the driven route's lane centers from `gps_offset_m`, `gps_forward`
and `gps_opposite` using the live planner's 4.2 m spacing. This works on existing captures
with those fields. F6 previews already contain the planner's lanes. Native traffic hints
and off-route asset links retain GTA's 5.4 m spacing (1.0 US `0x44DB00`, `0x42EA0D`–`0x42EAF9`).
Physical road widths and speed limits remain unknown. A bounding box can include empty space,
road surface or an overhead lamp arm. Keep the driver's `rays_m` as additional clearance observations.

## Offline world snapshots

The Python reader loads an extracted run directory without GTA or a build. Use the zero-based frame number shown in `world.html`. The first command processes the entire run and writes `snapshot-210.json` with the selected frame's vehicle profiles and road geometry included. The second renders the same model in the viewer.

```powershell
python -m tools.gameplay_tests.ride_snapshot build/test-runs/<run_id> --frame 210 --waypoints 20
python -m tools.gameplay_tests.ride_world build/test-runs/<run_id> --waypoints 20
```

`ride_model.py` defines immutable `WorldSnapshot` values. `ride_snapshot.py` joins observations to shared model profiles and road nodes as it streams the run. `Recording.snapshots()` excludes the previous driver's decisions and target speed. The viewer pairs those diagnostics with each observation separately.

```python
from tools.gameplay_tests.ride_snapshot import Recording

for world in Recording("build/test-runs/<run_id>").snapshots(waypoints=20):
    ego = world.ego.motion
    lateral, forward, vertical = ego.body_velocity_mps
    for car in world.vehicles:
        right, ahead, up = ego.pose.local_point(car.motion.pose.position)
        relative = ego.pose.local_vector(car.motion.velocity_mps - ego.velocity_mps)
    if world.road.match:
        segment = world.road.segments[0]
        if segment and segment.lane_counts:
            forward_lanes, opposing_lanes = segment.lane_counts
```

- Time: `delta_ms` uses actual elapsed game time and is `None` on the first frame. Identify traffic by run, entity kind and handle. The probe does not supply persistent handles for world objects.
- Geometry: `Bounds.corners(pose)` transforms all eight local box corners, preserving asymmetric overhangs and tilt. `speed_mps` is horizontal magnitude. Body velocity uses the full right, forward and up axes. Unknown physical limits and missing geometry remain `None`.
- Road: the matcher searches the first 16 GPS segments and interpolates Z at the XY projection. It rejects offsets beyond 32 m horizontally or 3.5 m vertically and breaks horizontal ties by elevation. The cyan line marks the matched segment. `lateral_m` is signed distance to its centerline, positive right. A match does not establish lane occupancy.
- Preview: `waypoints` includes the segment start and up to N destinations. `available_m` measures the preview from the projection along the 3D polyline. If no match exists, the model preserves the GPS prefix for inspection and leaves distance unknown. `waypoint.exits` includes adjacent roads, while `road.segments` follows the GPS sequence. Missing link or lane data stays unknown.
- Identity: `route_version` joins to the saved GPS list. `revision` changes when the target or route changes, and stays stable when GPS trims passed nodes. Use it within one recording.

## Path generation and replay

```powershell
python -m tools.gameplay_tests.ride_world build/test-runs --all --output build/ask-for-ride.html
python -m tools.gameplay_tests.ride_world build/test-runs/<run_id> --paths
python tools/test.py --native self-driving
```

The first command creates one standalone HTML file with a recording picker. Each recording is compressed separately and decompressed by the browser when selected. The picker remembers each recording's frame during the session. Use the frame number box to jump, or append `#run=a065bf2b&frame=328` to the URL to open the stopped-car example. The second command writes an individual `paths.html` next to `world.html`. Both use the repository's LLVM-MinGW toolchain to build the optimized 32-bit replay executable. Opening the finished page requires only a modern browser with `DecompressionStream` support for the combined file.

The default **Local lattice** shows alternatives through the nearby scene. Click a curve or use the selector to inspect footprints, length, peak sampled absolute curvature, minimum radius and gaps. Click empty space to see all paths. **Lattice** shows cross-section samples and the connections tested between them. The dashed graph links connect sample centers; the solid candidate curves show actual spline geometry. Pink indicates current traffic occupancy, red indicates fixed obstructions and grey indicates a steering or geometry rejection. **GPS** toggles the route and match. **Recorded motion** adds the ride's velocity arrow and a dashed trace of up to 3.5 seconds of subsequent recorded positions. Playback always advances through the recording.

`GenerateLocalPaths` and `BuildLattice` in `local_paths.cpp` use the same search. `BuildLattice` also returns the graph for diagnostics. They project nearby objects, vehicles and pedestrians onto up to four cross-sections along the GPS lane guide, typically 13 m apart. The search adds samples in gaps between expanded obstacles, in adjacent lanes and on the inside and outside of bends. Quintic splines connect the layers. A branch must satisfy the sampled curvature limit from the steering lock and wheelbase, and clear the fixed collision proxies. Sampling is at most 0.5 m apart. The reported gap is the minimum sampled separating-axis distance between upright boxes, capped for display at 4 m. These are geometric approximations; missing scenery, overhanging meshes, narrow gaps, vehicle tilt and contact between samples can affect results.

The lattice treats driverless or abandoned vehicles moving below 0.25 m/s as fixed obstacles, using the same parked-car rule as prediction. If the normal clearance leaves no forward path, the lattice retries with a 5 cm margin and preserves the original stop option. Moving vehicles and queued drivers can still leave the center path available as a conditional follow option.

The yellow stop marker is a possible endpoint before the first obstruction. A stop does not establish that braking can reach it. Lateral options avoid the current traffic footprints. The generator keeps up to three distinct paths on each side, favoring a return toward the lane with limited lateral movement. It can return an empty set if the sampled forward connections fail or the GPS clears. This view shows path generation only; speed, prediction, scoring and reverse recovery happen later. Paths can encroach on the opposing lane or leave the road; the recording does not identify safe pavement or sidewalks.

Local JSON settings are `clearance_m` (default 0.18), `roadside_m` (default 6.5 per side beyond the outer guide; zero disables this extra search), and `local_preview_m` (default 56, capped at 60 m to match object coverage). With no `solids.json`, the replay uses the coarser object bounds. `--refresh` needs the managed instance referenced by the run summary.

`world_snapshot.h` owns the native snapshot values. `path_generation.h` declares the generators in `selfdrive::planning`:

```cpp
CandidatePaths GeneratePaths(const WorldSnapshot& world, const GenerationConfig& config);
```

Each call returns fresh values. The function reads no game memory, clock, files, caches, previous decisions or random numbers. `ride_paths.py` and `ride_paths.cpp` handle the binary replay protocol and timing outside the generator. Timing covers one native call, excluding transport and drawing. The live planner calls `GenerateLocalPaths` in FLOW and THREAD, and `GeneratePaths` in THREAD.

The **Steering fan** comparison (`GeneratePaths` in `path_generation.cpp`) uses only the ego vehicle and explicit configuration. It works with cleared GPS. It integrates a planar kinematic bicycle at the rear axle, then transforms back to the vehicle model origin to draw the footprint. The rear axle comes from the model's wheel positions, falling back to half a wheelbase behind the origin. A missing wheelbase or steering lock yields no candidates. Travel is backward if signed body speed is below −0.5 m/s, forward otherwise. The horizon is 3.5 seconds of horizontal speed clamped to 30–120 m. Samples report model XYZ at constant elevation, body heading, signed rear-axle curvature and positive rear-axle travel distance in 0.5 m increments plus the endpoint.

Initial curvature is `tan(steerRad) / wheelbaseM` with steering clamped to lock. Each candidate smoothly unwinds the current steering while introducing a different curvature profile. The default set contains one unwind, four turns per side, two S-shaped shifts per side and one out-and-back maneuver per side. Opposite steering pulses restore the heading of the unwind path. The pulse angles are nominal; steering limits or the preview horizon can shorten them. `PathId` identifies the family and signed variant (+ left steering, − right). The 4.2 rad/s steering rate is an experimental setting based on the existing driver's default, assuming constant speed with a 2 m/s floor for departure. This model does not simulate grip, braking, slip, terrain or collision response.

The fan neither scores nor selects paths, and its curves can cross obstacles. The HTML stores relative XY (2 cm increments), heading and summaries.

For comparisons, save a JSON file such as `{"spacing_m":0.25,"steer_rate_rad_s":3,"turn_degrees":[10,25,45,80],"shift_degrees":[10,22],"avoid_degrees":25}`. Shared settings include `preview_seconds`, `min_preview_m` and `max_preview_m`. Use `--config` or `--source` independently or together. An alternate translation unit must implement the same `GeneratePaths` signature; the viewer then shows that implementation alone. Use separate output names to keep both experiments:

```powershell
python -m tools.gameplay_tests.ride_world build/test-runs/<run_id> --config experiment.json --output build/tuned.html
python -m tools.gameplay_tests.ride_world build/test-runs/<run_id> --source alternative.cpp --output build/alternative.html
```
