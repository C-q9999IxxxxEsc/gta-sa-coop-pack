# Ask for Ride (`AskForRide.asi`)

`ask-for-ride` is a sub-mod for **Pedestrian Robbery & Talk** (`ped-robbery`, `PedRobbery.asi`).
`PedRobbery.asi` provides the driver targeting interface, bottom-right RDR2-style HUD, speech/subtitles, and SA:COOP ped ownership handoff; `AskForRide.asi` owns the passenger ride state machine and an autonomous direct-physics driving controller powered by the verified GPS road route.

## Driver-seat AI

Set a pause-map waypoint while driving a car or monster truck. Release the driving controls
and press **I** to start. Press **Y** to change pace, or **I** again to take over.
Steering, pedals, handbrake, exit, losing control of the car or clearing a distant waypoint
also ends the trip. At arrival the planner brakes to a stop before disengaging.
The existing passenger controls stay available during NPC rides.

`[Keys] AutoDriveKey=I` in `scripts/AskForRide.ini` changes the toggle. Use `OFF` to
disable it. Existing INIs without the key use **I**. Driving always starts in manual mode.

## Mod dependency & decoupling

- Declared in [modpack/mods/ask-for-ride/mod.json](../modpack/mods/ask-for-ride/mod.json) with `"dependsOn": ["ped-robbery"]` and `"defaultEnabled": true`.
- Disabling `ask-for-ride` leaves `PedRobbery.asi` fully functional without any ride prompts (falling back to `"Wave On"` / `"Farewell"`).
- Disabling `ped-robbery` in the launcher or CLI automatically disables `ask-for-ride`; enabling `ask-for-ride` automatically enables `ped-robbery`.

## PedRobbery Extension API (`PedRobberyGetHostApiV1`)

The versioned C ABI lives in [modpack/mods/ped-robbery/ped_robbery_api.h](../modpack/mods/ped-robbery/ped_robbery_api.h). No C++ STL containers or heap allocations cross the DLL boundary.

- **Host export**: `PedRobbery.asi` exports `PedRobberyGetHostApiV1(uint32_t size, uint32_t version)` returning `const pedrob::api::HostApi*`.
- **Lazy binding & load-order independence**: `AskForRide.asi` never calls into `PedRobbery.asi` from `DllMain`. Instead, it binds on its main-thread tick (`TickHostBinding`), checking `PedRobbery.asi` first and falling back to `CreateToolhelp32Snapshot` for `DevHotReload.asi` shadow-copied `PedRobbery.*.dll` binaries.
- **Bidirectional hot-reload safety**:
  - When `AskForRide.asi` reloads, `HotReloadShutdown()` releases any active driver back to ambient traffic (`clearControlOverride` + `CAR_WANDER_RANDOMLY`) and calls `host->unregisterExtension(token)`.
  - When `PedRobbery.asi` reloads, `ShutdownInteraction()` calls `ext->onHostShutdown()` on all extensions before unloading, so `AskForRide.asi` drops its cached `HostApi*` and re-binds cleanly on the next tick.

## Co-op GPS & Physics Drive Bridge (`CoopGetVehicleDriveApiV1`)

Defined in [src/client/shared/api/VehicleDriveApi.h](../src/client/shared/api/VehicleDriveApi.h) and implemented in [Gps.cpp](../src/client/features/waypoint/Gps.cpp) and [Vehicles.cpp](../src/client/entities/vehicle/Vehicles.cpp):

- **`copyWaypointRoute` / `planRoadRoute`**: copies 3D points from A* over `ThePaths` (`0x96F050`). The radar and driver both interpolate road elevation at the car's position. A bridge more than 3.5 m above or below the vehicle cannot keep the route locked just because its XY coordinates match. A short lane change on the same road keeps the route stable. Map pins only specify XY; when two roads overlap exactly, place the pin a little farther along the intended road.
- **Road search marks**: the nearest-node search clears and sets `0x200` in `CPathNode` flags (1.0 US `0x44F926`, `0x44F9C9`, `0x44FA96`, `0x44FB3B`). This temporary marker can persist around the player. Rejecting marked nodes put the junction pickup on the opposite carriageway about 18 m away. GPS ignores the marker while still filtering water, parking and roadblocks.
- **`setControlOverride` / `clearControlOverride`**: installs a short-TTL (250 ms) override inside `Vehicles.cpp`'s existing hook on `CCarCtrl::SteerAICarWithPhysics` (`0x437C20`), writing `CVehicle::m_fSteerAngle` (`+0x494`), `m_fGasPedal` (`+0x49C`), `m_fBrakePedal` (`+0x4A0`), and `bIsHandbrakeOn` (`+0x428` bit 5) directly inside GTA's physics loop without fighting GTA's stock AI. The 250 ms TTL ensures hot-reloads or crashes never leave a vehicle stuck under stale controls.

The separate `CoopGetPlayerDriveApiV1` export uses the same API layout. GTA 1.0 US calls
`CAutomobile::ProcessControlInputs` (`0x6AD690`) through the virtual call at `0x6B4CD4`.
The hook lets GTA process inputs first, then applies the command only while the local player
remains the driver of the same owned car. Manual input and forced braking take priority.
Only NPC rides fall back to GTA's stock waypoint-driving commands when the bridge is unavailable.

## Live trajectory planner

The live trajectory planner is always used for ride driving. At the configured interval the
planner copies the current GPS route and nearby live GTA pools into owning world snapshots,
predicts nearby vehicles and pedestrians, checks candidate trajectories, then runs `FollowPlan`
on every game tick to refresh the co-op physics override. `WhiskerGuard=1` adds
an optional static-wall speed/stop guard.

The planner applies a selected trajectory only when its hard feasibility checks pass. If route
geometry is missing, no safe candidate is available, or the plan expires, it brakes and retries;
it does not execute the planner's minimum-violation fallback or switch to another controller.
`AskForRideGetPlannerStateV1` exposes current planner status and candidate/actor counts
without changing the original probe-state ABI.

Selected runtime settings are in `scripts/AskForRide.ini`:

| Setting | Default | Purpose |
|---|---:|---|
| `DebugLogging` | `0` | Set to `1` to arm a single continuous recording when the plugin loads. |
| `MaxLogMiB` | `256` | Maximum size of each `.ride` file, in MiB (1–1024). |
| `PreviousTailPenalty` | `0.15` | Extra cost for continuing the previous trajectory. A fresh plan can still follow the same lane. |
| `LaneCenteringWeight` | `0.04` | Cost of lateral deviation from the preferred lane. The opposing-lane penalty is separate. |
| `DynamicRiskBufferMeters` | `0.55` | Extra clearance around predicted vehicles and pedestrians, in addition to prediction uncertainty. |
| `DynamicRiskWeight` | `2.50` | Weight of the time-discounted penalty for entering that buffer (`dynRisk`). |
| `ComfortWeight` | `0.04` | Weight of the penalty for acceleration, jerk, lateral acceleration and rapid steering (`comf`). |
| `HardTrackingCutoff` | `1` | Reject peak tracking error above 3 m. With `0`, charge 0.10 per excess metre instead. |
| `SpeedWeight` | `2.50` | Weight of the mean squared fractional shortfall below the requested speed (`spd`). |
| `ProgressWeight` | `6.50` | Reward weight for distance traveled along a candidate path (`prog`). |
| `StaticBufferWeight` | `1.00` | Weight of the soft static-obstacle clearance penalty (`stBuf`). |
| `HardStaticObstacles` | `1` | Reject paths whose swept volume hits sampled static collision geometry, including buildings. |
| `ClearanceRecoveryMeters` | `2.5` | Maximum travel in either direction to regain the full static margin. Set to `0` to disable clearance recovery and automatic reverse. Maximum `6`. |
| `HardPredictedCollisions` | `0` in the managed test instance | Keep predicted vehicle/pedestrian conflicts as risk penalties rather than hard rejections. |
| `ReplanIntervalMs` | `75` | Snapshot/replan cadence; controls are still refreshed every tick. |
| `HorizonSeconds` | `2.5` | Trajectory and path-search horizon. |
| `PredictionRangeMeters` | `100` | Nearby actor sampling/prediction range. |
| `NormalSpeedMps` / `HurrySpeedMps` | `18` / `45` | Requested planner speeds. The axle model extrapolates above 31.3 m/s. |
| `MaxLateralAccelMps2` | `10.5` | Planner cornering ceiling. |
| `RoadsideSearchMeters` / `RoadsideCandidateOffsetMeters` | `6.5` / `2.0` | Search beyond lane guides and add shoulder/oncoming-side bypass candidates. |
| `HardVehicleMarginMeters` / `HardPedMarginMeters` | `0.15` / `0.40` | Predicted vehicle and pedestrian margins apply during clearance recovery and when `HardPredictedCollisions=1`. Traffic risk remains scored in ordinary driving. |
| `FollowCrossTrackGain`, `FollowHeadingGain`, `FollowSpeedKp` | `0.80`, `1.05`, `3.8` | `FollowPlan` tracking gains. |

Both cutoff modes score tracking error and skidding independently of `ComfortWeight`. The tracking
cost adds 0.05 times the squared peak error in metres up to the cutoff and 3 times the fraction
of axle substeps spent skidding or locked above 0.5 m/s. For example, 2 m of error costs 0.20
and skidding for 20% of the rollout costs 0.60. In offline simulation, `trajectory.wTracking`
and `trajectory.wSkid` set these weights.

### Driving modes

The live driver and `ride_sim` share a synchronous `DrivingSupervisor`. It samples the current
ego pose and throttle each tick and reuses the latest snapshot's collision boxes between replans.
A mode change requests a fresh world and plan immediately. A car without a driver, or one that
stays within 0.5 m of its anchor for over 1.5 s, counts as a fixed obstacle. Leaving the snapshot
discards its track.

- **FLOW** runs the forward lattice. Below 5 m/s a blocked plan or less than 12 m of clear
  corridor switches to **THREAD**. A viable FLOW rollout must travel more than 12 m and
  still be moving at the end.
- **THREAD** caps speed at 5 m/s, uses a 0.12 m car margin and tries a forward steering fan
  when the lattice cannot produce a departure. It checks FLOW again with more than 18 m
  clear. Handback requires a fresh viable rollout and less than 25° of heading error.
  After a failed check it waits for a metre of displacement or a new opening before probing again.
- **UNSTICK** can enter from either forward mode below 0.8 m/s if no forward arc clears
  2.5 m, an opposing or sideways stopped vehicle blocks a lateral bypass, or more than 0.8 m
  of commanded creep goes unfulfilled. Only throttle above 25% contributes to that distance;
  moving above 1.5 m/s clears it. There is no elapsed stall or cooldown requirement.

THREAD and UNSTICK may drive away from a parked vehicle that is already inside the margin or
touching the car: the gap may not shrink by more than a centimetre and must exceed the margin by
the end. Parked vehicles get no drift allowance in these modes. When the car is standing and fixed
obstacles reject every THREAD departure, that counts as a deadlock; waiting for moving traffic
does not. `ask-for-ride/reverse-out` forces a live retreat.

THREAD can immediately try a slow forward departure if a static part is already inside the normal
margin. Each such part must have positive clearance
and retain or increase that clearance throughout the manoeuvre, allowing for floating-point roundoff.
The driver checks swept motion and requires every part to regain the normal margin within the configured
distance. Replanning retains the distance already travelled. Other obstacles keep their normal margins.
Forward recovery targets 3 m/s and rejects speeds above 4 m/s.

Automatic reverse requires `HardStaticObstacles=1`, a positive clearance budget and a complete
static-object query. UNSTICK checks seven reverse steering angles through braking and scores
backing distance and open space in front of the resulting pose. The follower projects both
the vehicle and trajectory onto the rear axle, brakes before changing direction and compensates
for grade and drag in either gear. The initial reverse target is 3 m at up to 3.2 m/s.
An opening or blocked rear can end it earlier. Failed departures increase the target to at most
6 m and alternate steering preference; 1.5 m of forward progress resets escalation.

If all seven arcs fail, the planner tries a one-second full-lock wiggle, reversing the steering
halfway through. Both directions must pass the same checks to be selectable. An unsafe pulse
leaves the brake applied. UNSTICK always hands back to THREAD. A boxed-in pose must gain
space, move, register new wasted drive effort or have a reverse arc become safe before another
attempt. Replanning preserves
the reverse distance, initial clearance budget and wiggle start. Reverse enforces predicted
traffic clearance even with `HardPredictedCollisions=0`.
With `WhiskerGuard=1`, the rear rays guard reverse travel. Incident replays use the same gate;
set `trajectory.reverseOnStaticStall` to `false` to compare against forward-only recovery.

The planner works backwards from each bend, reducing available braking as cornering uses more
grip. It applies the slope contribution separately. The approach assumes normal braking
(9.5 m/s² live) so that extra braking capacity stays in reserve. When the car is already too fast
for the bend, `Cruise`, `Moderate` and `Slow` can request up to 12 m/s². A lower requested speed on a
straight road does not trigger this correction. `Follow` and stop profiles retain their own limits.
In offline simulation, `trajectory.cornerBrakeMps2` caps the correction.

The follower uses measured vehicle pitch for braking. The axle model projects gravity along the slope
and back into the horizontal plane used for speed and distance. Downhill braking reserves additional
pedal travel to counter gravity.

Vehicle collision boxes are read from `CEntity::GetColModel`; buildings use their collision solids
instead of broad model-wide bounds. The two-axle model reads each vehicle's converted handling data,
including brake strength and bias, traction, drag, driven axles and gear table. The planner and follower
use the current gear and, for automobiles and monster trucks, the transmission's inertia values.
The Admiral calibration still supplies the base grip scale, yaw response, coasting loss and fallback
parameters when data is missing. Wheelbase and rear axle position are estimated from the collision box.
Steep slopes, unexpected traffic and collisions can still cause prediction errors.

### Capture and replay one ride

Leave `DebugLogging=0` and press **F6** before asking for a ride.
The game confirms `RIDE LOG ON - ONE TRIP`. `RIDE [REC]` appears when the planner starts
driving. Press **F6** again to stop early or cancel before boarding. Recording switches off
at arrival or exit. Press F6 during a ride to start a new file at the next replan.
Change `[Keys] DebugLoggingKey=F6` to rebind the shortcut, or use `OFF` to disable it.
The shortcut leaves the INI unchanged. `DebugLogging=1` arms the first trip at each startup;
the old `RecordSlowdowns` setting is ignored.

Each file in `%TEMP%\AskForRide` contains every planner replan and the intervening control
ticks, including cruising and stops in traffic. Changing the destination keeps the same file.
While pulled over or waiting for a waypoint, the planner is idle. Recording resumes in the
same file, and physics replay skips the gap. A size-limit or write error stops recording
and displays a warning. Slow storage can cause a hitch. Old recordings remain until removed.

For automated waypoint and Downtown tests, add `--record-ride` to `--planner` to capture
the drive. To limit disk usage, import only the latest file:

```powershell
python tools/test.py ask-for-ride/downtown-junction --game --planner --record-ride --instance dist/ride-incidents/instance
$log = Get-ChildItem "$env:TEMP\AskForRide\*.ride" | Sort-Object LastWriteTime | Select-Object -Last 1
python -m tools.gameplay_tests.ride_incidents $log.FullName --view
```

The importer accepts individual files or folders, including legacy slowdown clips, and defaults to `%TEMP%\AskForRide`.
It creates `build/ride-incidents/<case>/` for each file. `--view` adds a standalone `paths.html`.
To browse all imported cases together or try another speed in one case:

```powershell
python -m tools.gameplay_tests.ride_world build/ride-incidents --all
$case = (Get-ChildItem build/ride-incidents -Directory | Sort-Object Name | Select-Object -Last 1).FullName
python -m tools.gameplay_tests.ride_sim $case --modes raw reactive --output build/baseline.json
python -m tools.gameplay_tests.ride_sim $case --modes raw reactive --speed 26 --output build/faster.json
python -m tools.gameplay_tests.ride_physics $case --axles --instance dist/ride-incidents/instance
python -m tools.gameplay_tests.ride_physics $case --axles --instance dist/ride-incidents/instance --route-grade
```

`RIDELOG9` records the handling profile, gear and inertia. For older cases, `--instance` reconstructs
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
  withheld fallback. `ticks` contains pre-guard controls, sensor ranges, final commands and bridge
  acceptance. Candidate samples are `[seconds,x,y,z,heading,speed,acceleration,curvature,steer,gas,brake,distance]`.
  Forecast samples are `[seconds,x,y,z,heading,speed,sigmaLong,sigmaLat,sigmaHeading]` in SI units.
  Conflict errors require a continuous same-model track through the forecast time.
- **Closed-loop sim** starts from the first observation. Use `--start-frame N` in `ride_sim` to
  start closer to a problem, `--config-json` to override weights, or `--prediction-model` to compare
  predictors. Incident simulations use the trigger settings, captured replan times rounded to plant
  ticks, and the initial GPS preview, even for distant destinations. Compare reduction in straight-line
  distance to the pin, seconds stopped and contacts within the clip. Missing initial GPS geometry
  prevents closed-loop simulation. The simulator starts without earlier plan history and cannot resample
  GTA wall sensors, subsequent route changes or the full GTA physics response. Use the recorded
  decision view to establish what actually happened.

## Ride states, controls & configuration

Configured via `scripts/AskForRide.ini` (`[General]`, `[Planner]`, and `[Keys]`):

| Phase | HUD status | Controls (with default `HOST` keys) |
|---|---|---|
| `Boarding` | `BOARDING` | `[X]` Cancel Ride |
| `WaitingForWaypoint` | `SET DESTINATION` | `[ESC]` Mark Spot on Map, `[X]` Get Out |
| `Driving` | `EN ROUTE <m>` / `HURRY <m>` | `[Y]` Hurry Up! / Slow Down, `[N]` Pull Over, `[ESC]` Change Map Marker, `[X]` Stop & Get Out |
| `PulledOver` | `PULLED OVER` | `[N]` Resume Ride, `[ESC]` Change Map Marker, `[X]` Get Out |
| `Arrived` | `ARRIVED` | `[ESC]` Mark New Destination, `[X]` Get Out |
| `Exiting` | `STOPPING` | Holds vehicle strictly braked until CJ steps out, then hands driver back to ambient traffic |

## Coexistence with Waypoint Auto-Clear (#20)

`AskForRide.asi` reads the map waypoint (`FrontEndMenuManager + 0x2C`, `CRadar::ms_RadarTrace`) read-only. When `Waypoint.cpp` auto-clears the custom map waypoint on arrival, `ClassifyWaypointState()` recognizes disappearance within `WaypointAutoClearGraceRadius` (default `45.0` m) as arrival and smoothly stops the vehicle instead of treating it as a manual waypoint cancellation.

## Live regressions

Run from the checkout with a managed instance and free-roam save:

- `python tools/test.py waypoint/san-fierro-airport-decks --game` — keep one waypoint while moving the car from the access road to the expressway and back at `(-1510.375, -290.625)`. The route must start at area 25 nodes `746 → 409 → 746`, holding each selection through a GPS refresh. A second pin on the expressway must survive passing underneath and clear on the upper road.
- `python tools/test.py ask-for-ride/dense-traffic --game` — in Hurry mode, pass eight staggered cars on Grove Street, merge and reach the open stretch 32 m beyond the queue within 8.5 game seconds at 14 m/s or more. The probe checks vehicle health, clearance, GPS stability and minimum speed.

### Closed-loop offline driving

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

The simulator starts at the first observation. GPS node elevations describe the road deck. The
model origin is above the deck by the negated lower Z bound. An incomplete route can be extended
with a complete GPS revision to the same pin at a shared directed link. Static COL geometry is
pooled across the recording. A model with zero upright parts contributes no obstacle; only missing
COL data falls back to aggregate bounds.

Every third 40 ms tick, `PredictWorld` uses the current observation and up to 20 past snapshots.
`PlanDriving` generates spatial alternatives, pairs them with speed profiles and rolls them
through V2 for 3.5 s by default (4.0 s in the aggressive profile). It also replays the previous
plan's remaining inputs from the measured state. The evaluator checks swept static footprints
between samples and moving actors at matching times. Feasibility is separate from cost.
`FollowPlan` tracks the selected trajectory at each tick and `SimulateAxles` advances the car.
This experiment runs entirely offline. The playable driver
and the V1/V2 physics replay comparisons remain available.

Arrival is first entry within 15 m of the actual pin, followed by braking. The audit includes
braking through rest and counts overlaps deeper than 5 cm. `collision_events` combines consecutive
overlapping ticks, including rear contacts even if their classification changes. `clean_on_time`
requires arrival within 35 s for the junction or 120 s for Downtown traffic and zero audited
contacts. Diagnostic playback allows another 25 s before timeout. This offline measure differs
from the live benchmark's arrival, density, health and progress requirements below.

The measurements have limits: collisions have no physical response, actors can appear or disappear
as GTA streams them, and traffic capture is centered on the recorded car. The JSON reports time
outside the original vehicle and pedestrian capture radii and time past the last recording sample.
After that sample only static geometry remains. A clean replay cannot establish safety in missing
traffic. Timings depend on the machine; the simulated inputs and decisions do not use wall time.

#### Tuning an offline driving profile

The simulator accepts scalar numeric and boolean JSON overrides for `GenerationConfig` (`path`),
`PredictionConfig` (`prediction`), `TrajectoryConfig` (`trajectory`) and `FollowConfig` (`follow`).
Select the discrete prediction model with `--prediction-model` in the simulator CLI or
`--sim-prediction-model` when exporting the viewer. The ready-to-edit starting point is
`tools/gameplay_tests/ride_sim_aggressive.json`. It searches up to 10 m beyond
the road guide and adds optional path centers 2.5 m beyond the outer lane guides, prefers speed
and progress over lane-centering and comfort, targets the calibrated
31.3 m/s speed, and uses stronger steering/throttle response. Pedestrian predictions stay enabled,
but a `hardPedMarginM` of −1.5 m lets the planner select trajectories through pedestrian boxes;
the pedestrian soft-risk multiplier is 0.05. Static obstacles and vehicles keep their normal hard
constraints. This profile is intentionally capable of hitting pedestrians and is only for offline
experiments—do not enable it in the game.

Run just the matched yielding replays, or provide another JSON file to adjust the aggressive
profile. Custom keys are checked against the C++ config fields, and effective overrides are stored
in the benchmark JSON:

```powershell
python -m tools.gameplay_tests.ride_sim build/test-runs/4419256403aa4ebc8f70fe3e850eea7d build/test-runs/570d7e18c56949a986ef9b1a45cc11f8 build/test-runs/fd55b3f6a9a14480bb3d4b299f279f5a --modes reactive aggressive --output build/ride-sim-aggressive-eval.json
python -m tools.gameplay_tests.ride_sim build/test-runs/570d7e18c56949a986ef9b1a45cc11f8 --modes aggressive --config-json build/my-aggressive.json
python -m tools.gameplay_tests.ride_world build/test-runs --all --sim-config-json build/my-aggressive.json --output build/ask-for-ride.html
```

In the viewer, choose **Aggressive · Yielding replay** to compare it with balanced yielding at
the same simulator time. Actual overlaps remain visible in the collision strip and event menu.

#### Recorded benchmark results

Default settings, full-tick captures. Each cell shows **arrival seconds / contact events**.
The times measure first entry into the goal radius, so the final stop can come later.

| Capture | Deadline | Yielding | Raw | Reduced grip and thrust |
|---|---:|---:|---:|---:|
| Junction `44192564` | 35 | 28.96 / 0 | 29.60 / 1 | 29.24 / 1 |
| Traffic `570d7e18` | 120 | 119.92 / 0 | 129.56 / 2 | 123.04 / 2 |
| Traffic `fd55b3f6` | 120 | 119.64 / 0 | 118.68 / 0 | 120.08 / 0 |

All nine runs reached the pin radius without static contacts. The default runs spent 4.07,
5.98 and 0 seconds respectively past the recording, including braking. The two long runs also
spent 25.32 and 29.16 seconds outside the recorded vehicle radius. One vehicle spawn was
deferred in the second long run. Use `#run=44192564&view=sim&mode=raw&frame=525` to inspect
the remaining junction conflict with car 6147. The three captures informed development;
they are a regression set, not independent evidence of a live success rate.

#### Aggressive profile trial

The same three captures, with yielding traffic and nominal simulated grip:

| Capture | Arrival | Contact events | Maximum speed | Planner p95 |
|---|---:|---:|---:|---:|
| Junction `44192564` | 29.04 s | 2 | 20.38 m/s | 12.64 ms |
| Traffic `570d7e18` | 122.20 s | 2 | 31.50 m/s | 20.46 ms |
| Traffic `fd55b3f6` | DNF (133.79 m left) | 1 | 32.49 m/s | 18.93 ms |

It produced **0/3 clean on-time arrivals**, versus 3/3 for balanced yielding: the junction arrived
on time but had contacts, the first long run arrived 2.20 s late with contacts, and the second
timed out 133.79 m short after 145 s. Two peaks exceeded the 31.3 m/s calibration range; that
vehicle-model behavior is extrapolated. Wider search increased planner p95 to 12.6–20.5 ms.
This confirms the profile knobs can produce the requested riskier choices, but it is not safe,
real-time ready or suitable for live play. Use the viewer's aggressive-mode event list to inspect
the overlaps and timeout. In `570d7e18`, the event audit reports pedestrian overlaps at 29.84 s
(handle 5892) and 84.56 s (handle 9473): use
`#run=570d7e18&view=sim&mode=aggressive&frame=746` and `#run=570d7e18&view=sim&mode=aggressive&frame=2114`.

### Ambient traffic benchmarks

`python tools/test.py ask-for-ride/downtown-junction --game --benchmark`

Isolate the uphill ramp and two consecutive turns on the Downtown route. Start westbound on the lower road at `(1890, -1498)` and drive to `(1640.625, -1440.875)`. Check the GPS approach, then require visits within 12 m of `(1769, -1470)` and `(1749, -1440)` in order on the upper street. The ride has 35 game seconds to arrive, with a 12 s no-progress cutoff. Require four distinct moving ambient vehicles including one approaching across the ride's path. The process limit is 95 s and the batch limit is five minutes.

`python tools/test.py ask-for-ride/downtown-traffic --game --benchmark`

Take a Hurry ride from the northbound approach at the Grove Street junction (`2344.625, -1643.5`) to Downtown LS (`1342.5, -1280.75`, about 1.07 km in a straight line). GTA generates traffic at a 1.75 car density multiplier with normal pedestrians. A successful ride must encounter at least ten distinct moving ambient vehicles within 35 m, including one approaching across the car's path, and enter the ride's Arrived phase at the marked junction. The 31 m position check allows for the game's 30 m waypoint auto-clear and one tick of travel.

The timer starts when driving begins. Fail after 120 game seconds, 20 seconds without getting at least 8 m closer to the pin, any emergency reposition, or health below 700. The runner reloads the plugin and resets the fixture between attempts in the same game, with a 190 s process timeout per run and a 12 minute batch budget. A clean gameplay failure counts against the score; a setup problem, lost process or incomplete cleanup aborts the batch. Four of five must pass. Omit `--benchmark` for one run.

Both scenarios use the same density, Hurry mode, health and reposition checks, and 4/5 scoring. `benchmark.json` in the first attempt's artifact directory lists all attempts and the median time of successful arrivals. Damage events count health losses separated by more than 500 ms (a proxy for impacts); passes count nearby same-direction cars observed ahead and then behind. Ambient traffic varies between runs.

### Recording the driving environment

Add `--record-world` to either Downtown case. This enables the test probe for that request only, including in a reused process. It leaves the driver and the usual timeline in place. Example for the managed Ask for Ride instance:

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
| `solids.json` | Object collision proxies from the managed instance's COL2/3 models. Each part stores local XYZ center, three half extents and yaw. Boxes, boxed spheres and steep faces are represented individually. For faces over 2 m high with more than 0.5 m of horizontal depth across the face, the extractor bounds each height band separately: 0.5 m bands over the top 2 m and up to 2 m below. This keeps the foot of a cliff from blocking the road above it. Use `--refresh` to regenerate geometry for older probe recordings; this cannot recover entities missing from the original scan. |

`summary.json` includes `world_capture` counts and timing, missing GPS or bounds, full object buffers and disagreements between live GPS lane counts and asset geometry. The runner reads the managed instance's `gta3.img` and IDE files after the ride. `--refresh` on the viewer command rebuilds that metadata using the same instance path. The default viewer uses the extracted data offline.

Native traffic uses 5.4 m spacing when placing lane anchors (1.0 US `0x44DB00`, `0x42EA0D`–`0x42EAF9`); the existing driver uses its own recommended GPS offset. Physical road widths and speed limits remain unknown. Object queries cover streamed entities by origin and may miss parts of large structures. A bounding box can include empty space, road surface or an overhead lamp arm. Keep the driver's `rays_m` as additional clearance observations.

### Offline world snapshot prototype

The Python prototype reads an extracted run directory without GTA or a build. Use the zero-based frame number shown in `world.html`. The first command processes the entire run and writes `snapshot-210.json` with the selected frame's vehicle profiles and road geometry included. The second renders the same model in the viewer.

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

### Admiral physics calibration and replay

```powershell
python tools/test.py ask-for-ride/vehicle-calibration --game --instance dist/ask-for-ride/instance
python -m tools.gameplay_tests.ride_physics build/test-runs --output build/ride-physics.json
python -m tools.gameplay_tests.ride_world build/test-runs --all --output build/ask-for-ride.html
```

The calibration scenario uses the vehicle drive API to control an NPC-driven Admiral with a passenger on the Los Santos airport runway. It records `calibration.jsonl` once per observed game tick, resets to the starting position between trials, clears the override and restores the fixture. The eight trials cover full throttle and coast, 45% throttle and 35% braking, full braking at two speeds, a 0.15 rad step steer at two speeds, a steering ramp and combined turning/braking. A pass means the data collection completed without damage. The model never commands the playable driver.

The V1 baseline `SimulateVehicle(state, input, physics, dtSeconds)` in `vehicle_physics.cpp` advances model-origin XY in metres, heading, signed horizontal forward speed and yaw rate. Inputs are applied front-wheel angle, signed throttle, brake, handbrake and grade. Use one game tick per call. The calibration is specific to model 445 and the observed 33–47 ms cadence. `AdmiralPhysics()` stores estimates separately from the measured snapshot fields.

- The four acceleration bands approximate observed shifts near 8.55, 18.3 and 26.35 m/s. Thrust interpolates between zero, partial and full pedal measurements with a decaying launch boost. Above the measured 31.3 m/s range the last band is extrapolated.
- The straight coast sweep lost about 0.109 m/s per tick after subtracting quadratic drag (`0.001 v²` m/s²). Partial braking scaled at about 34 m/s² per unit pedal, saturating around 26.33 m/s². These are game measurements. The handbrake uses a full service brake approximation; reverse thrust is extrapolated.
- A rear-axle bicycle model uses a bounded yaw rate response and an estimated lateral acceleration cap. The replay estimates current grade from the previous wheelbase of travel and holds it for the prediction. It assumes 20 m/s² gravity. There is no future terrain, gear history, tire slip, collision response or coupled braking/steering grip model. The observed limits are unsuitable as guaranteed safety margins.

Select **Physics replay** in the unified viewer or append `#run=44192564&frame=198&view=physics&ms=3000`. Choose a prediction horizon and compare the pink simulation with the dashed green recorded trace. Footprints show matching half-second instants and the endpoint. **Worst error** jumps to the largest position miss among moving starts for that run and horizon. Calibration also has a trial selector. To export the runway trials alone, run `python -m tools.gameplay_tests.ride_world build/test-runs/<calibration_run_id>`.

For each start, the native replay uses the observed initial state and the subsequent **applied controls** from the end of each tick. It never corrects the rollout using later observed poses. For sparse recordings it holds each end sample over the full elapsed interval. Both traces are interpolated to 100 ms increments with wrapped heading differences. No comparison crosses a trial boundary, vehicle change or emergency reposition. Incomplete horizons are excluded. The JSON report gives counts, median, 95th percentile and maximum absolute errors in XY distance, heading and signed speed, with a separate breakdown for starts moving at least 1 m/s in either direction. Adjacent starts have overlapping windows.

Initial results, median / p95 position error in metres for moving starts:

| Recording | 0.5 s | 1 s | 2 s | 3 s |
|---|---:|---:|---:|---:|
| Runway calibration `c4f0a195` | 0.005 / 0.200 | 0.018 / 0.375 | 0.054 / 0.571 | 0.114 / 0.819 |
| Downtown junction `44192564` | 0.043 / 0.195 | 0.123 / 0.731 | 0.606 / 3.273 | 1.368 / 7.154 |
| Downtown traffic `570d7e18` | 0.039 / 0.214 | 0.113 / 0.665 | 0.336 / 2.540 | 0.659 / 6.616 |

These are open-loop replay errors given the actual future controls. The runway data informed the parameters; the junction helped diagnose grade error. The two Downtown drives were performed by the existing driver. The largest three-second misses occur around changes in slope. Inspect junction frame 198 and traffic frame 264 before relying on long predictions.

#### Diagnosing three-second drift

```powershell
python -m tools.gameplay_tests.ride_drift build/test-runs/<junction_id> build/test-runs/<traffic_id> --output build/ride-drift.json
```

Use Downtown recordings with a complete control history. The tool rejects gaps within a continuous segment by comparing elapsed time against the physics timestep (within 2 ms for clock rounding). Each mode starts at the same moving frames, with errors measured at 0.5, 1, 2 and 3 seconds. Forward and right errors use the **recorded endpoint** axes. The report includes all windows, a separate summary for windows with unchanged health, and per-window signed errors. A drop in health can flag an impact. An unchanged value cannot rule out contacts.

The viewer offers three slope models for these recordings. The default **Hold current slope** keeps the original simulator baseline. **GPS slope ahead** projects the nearest GPS segment's rise per horizontal metre along the predicted heading each tick. It uses only the first 20 links available at the start; without a usable link it holds the starting estimate. Nearest XY can select the wrong deck at a crossing or extend the last slope beyond the preview. **GPS + surface speed** also converts horizontal speed to speed along the slope using `sqrt(1 + grade²)`, applies forces there and projects travel back onto XY. Neither experiment changes the live driver.

The CLI also tests flat ground and three diagnostics that use future observations. `measured-grade` and `measured-surface` replace GPS estimates with grades computed from the recorded vehicle's travel. Those estimates include suspension motion and lag at transitions. `measured-speed` supplies the recorded signed forward speed each tick while letting steering, heading and position evolve independently. These diagnostics help separate longitudinal from lateral errors. They are unavailable as predictions in the viewer.

Three-second endpoint errors, median / p95 / maximum in metres, including impacts:

| Recording | Moving starts | Held slope | GPS slope | GPS + surface speed |
|---|---:|---:|---:|---:|
| Junction `44192564` | 485 | 1.37 / 7.15 / 8.95 | 0.70 / 4.86 / 7.42 | 0.69 / 4.86 / 7.42 |
| Traffic `570d7e18` | 2,163 | 0.66 / 6.62 / 18.58 | 0.54 / 2.99 / 6.12 | 0.52 / 2.88 / 4.56 |
| Fresh traffic `fd55b3f6` | 2,168 | 1.07 / 7.46 / 18.48 | 0.75 / 4.39 / 10.80 | 0.70 / 3.71 / 10.80 |

- `#run=570d7e18&frame=264&view=physics&ms=3000&grade=route`: the descent levels out. Holding the initial slope predicts 42.78 m/s at the endpoint versus the recorded 28.32 m/s. GPS reduces the position error from 18.58 to 2.21 m. At junction frame 198, the uphill equivalent improves from 8.95 to 1.07 m.
- `#run=44192564&frame=556&view=physics&ms=3000&grade=surface`: yaw rate changes from −0.005 to −1.157 rad/s in one tick with almost straight wheels, followed by a health drop. All 29 remaining GPS errors over 3 m in this run overlap this event. Even supplying measured speed leaves a 6.30 m miss here. The simulator has no impact response.
- `#run=570d7e18&frame=163&view=physics&ms=3000&grade=surface`: a turn into the descent gets worse, from 2.44 m held to 4.56 m with surface speed. In this recording surface speed lowers the maximum miss but increases the count over 2 m from 218 to 267 versus GPS slope alone. The comparison uses overlapping windows, so a single manoeuvre can affect many starts.

The third recording was collected after implementing the two GPS experiments, on the same route with new traffic. The existing driver spent 30.3 seconds stationary and hit the 120-second deadline with 94.3 m remaining. The recording still covers every tick and reset cleanly. The downhill error at frame 267 dropped from 18.48 m to 1.65 m with GPS or 2.32 m with surface speed. Two other examples distinguish remaining sources of error:

- `#run=fd55b3f6&frame=2846&view=physics&ms=3000&grade=surface`: all 35 surface-speed misses over 7 m overlap frame 2859. The Admiral slowed from 8.08 to 5.82 m/s in 33 ms with zero brake while pedestrian 6666 near its front right changed X velocity from −1.38 to −6.07 m/s. This suggests contact even though vehicle health stayed constant. At frame 2846, supplying measured speed reduces the three-second miss from 10.80 m to 0.45 m.
- `#run=fd55b3f6&frame=2068&view=physics&ms=3000&grade=surface`: the road is nearly flat. Several steering reversals leave a 3.41 m lateral error and a 4.84° heading error even with measured speed. A controlled alternating-steering trial could isolate yaw response here.

`braking` in the report compares the first and subsequent ticks with at least 90% brake. For analysis only, it selects starts with at most 0.25 m/s vertical motion, at most 0.1 rad steering, at least 2 m/s forward speed at both ends and unchanged health. It subtracts estimated gravity and drag from the loss in 3D speed. In `570d7e18`, the median was 29.25 m/s² on onset (27 ticks) and 26.33 m/s² on continued braking (25 ticks). In `fd55b3f6` it was 29.25 and 26.32 m/s² (19 and 44 ticks). The current model uses one cap of 26.33 m/s². Test pulsed braking under controlled conditions before changing it: individual ticks may include contact or different wheel states.

#### Controlled response and grade trials

```powershell
python tools/test.py ask-for-ride/response-calibration --game --instance dist/ask-for-ride/instance
python tools/test.py ask-for-ride/grade-calibration --game --instance dist/ask-for-ride/instance
python -m tools.gameplay_tests.ride_calibration build/test-runs/<response_id> build/test-runs/<grade_id> --output build/ride-calibration.json
python -m tools.gameplay_tests.ride_world build/test-runs --all --output build/ask-for-ride.html
```

`VehicleCalibration.h` supplies the common live fixture. Each sweep starts after a one-second brake hold. It records the previous tick's applied controls and motion before issuing the next override. In addition to velocity and yaw, new recordings include vehicle health, body pitch sine, gear and four wheel states. On 1.0 US, `0x6B27E3` passes `CVehicle + 0x4B4` by reference to the transmission at `0x6D05E0`; `0x6A55E4`/`0x6A5737` and `0x6A5AB2`/`0x6A5C05` access the indexed 32-bit wheel states at `CAutomobile + 0x968`. The probe reads these fields only for the Admiral. The states are normal (0), spinning (1), skidding (2) and fixed (3). Gear 0 denotes reverse.

The viewer shows signed forward speed and the wheel states in native order. **Worst in trial** selects the largest endpoint error among all complete windows in that trial, including starts at rest. **Worst error** remains scoped to moving starts across the recording. The grade trials have no route data and use a held grade. The following measurements refer to V1.

- **Brake pulses:** approach at full throttle for 4.4 s. Compare one tick of full brake followed by three coast or full-gas ticks, and three brake ticks followed by three gas ticks, with and without 0.08 rad steering. The analysis subtracts quadratic drag from the loss in 3D speed and groups brake onset separately from continuation.
- **Alternating steering:** approach at full throttle for 2 s, then hold 24% gas for 3.2 s. Alternate ±0.11 rad every four or ten ticks, then ±0.30 rad every ten ticks. Measure time to reverse yaw from the first changed tick and approximate lateral velocity at the rear axle as lateral speed at the model origin plus `1.74265 * yawRate`. The estimate assumes a planar rigid body.
- **Reverse and shifts:** accelerate in reverse at 60% or full pedal for 3 s, brake for 1 s and launch forwards. A separate forward sweep accelerates for 5.2 s, brakes at 35% for 1.6 s and reapplies full throttle. Shift speeds are observed immediately before the gear changes; the discrete steps limit threshold precision.
- **Grade:** use the same stretch of road near Grove Street in opposite directions, starting at rest with 65% or full throttle. Compare second gear in the common 10–16 m/s speed band. After adding back drag, difference the mean acceleration between directions and divide by the difference in mean vertical velocity fraction. This estimates the response of the powered vehicle to grade, including drivetrain effects. It cannot independently identify the engine's gravity constant.

Results for `6bc1d203` (1,578 runway ticks) and `a590f0aa` (467 road ticks):

| Measurement | Observed | Simulator implication |
|---|---|---|
| Straight three-tick pulses | 29.250 m/s² on 7 lock onsets, 26.325 m/s² on 14 already-locked ticks, medians after drag | The ratio of 0.900 agrees with the Admiral's `traction_loss` of 0.90. A single brake limit misses the first tick. |
| ±0.11 rad every 4 vs 10 ticks | 59 vs 23 of 80 ticks with at least one skidding wheel; median yaw reversal times 80 vs 114 ms | The rate of steering changes affects grip. |
| ±0.30 rad every 10 ticks | Skidding on 80/80 ticks. Speed fell from 17.77 to 13.09 m/s at 24% gas; median yaw reversal took 161 ms. | At frame 941 the three-second rollout reached 20.83 m/s and overshot the heading change by 47.71°. Check coupled grip and speed loss before fitting yaw alone. |
| Reverse at 60% vs 100% | Peak magnitudes 11.65 and 11.74 m/s; stopped in 433 ms in both trials | Frame 1221 predicts −18.94 m/s at +1 s; the recorded speed was −11.54 m/s. Forward propulsion extrapolates poorly in reverse. |
| Gear cycle | 2→3 at 18.45 m/s, 3→4 at 26.46; 4→3 at 24.21, 3→2 at 15.71 | A speed-only gear lookup misses the difference between upshift and downshift points. |
| Second gear on the hill | Mean acceleration uphill/downhill was 4.10/8.48 m/s² at full pedal and 2.23/6.79 at 65%. Effective grade coefficients 15.71 and 17.22 m/s² respectively. | A fixed coefficient of 20 overstates the measured effect under power on this road. |

Use `#run=6bc1d203&view=physics&frame=941&ms=3000` for the largest turning miss. The first timed run `49cda3b6` remains available for comparison. Its nominal 120 ms steering intervals were applied as alternating two- and four-tick intervals (1.12 s left and 2.09 s right). The repeated fast trial used four ticks in each direction (1.61 s each). Runs `aeb01885` and `7e000dfe` failed the clock consistency check and are excluded. Results cover a single vehicle, runway and road with overlapping replay windows.

For full reverse, drag-corrected acceleration separates into two groups: approximately zero and at least 11.68 m/s². Splitting at the largest acceleration gap and comparing speeds **before** each tick puts the apparent thrust cutoff between 11.351 and 11.357 m/s in `6bc1d203`. The earlier run agrees within 0.001 m/s. One powered tick can carry the car past the cutoff, so clamping speed directly to that value would discard the observed overshoot.

#### Two-axle simulator (V2)

```powershell
python -m tools.gameplay_tests.ride_physics build/test-runs --axles --output build/ride-axles.json
python -m tools.gameplay_tests.ride_drift build/test-runs/<junction_id> build/test-runs/<traffic_id> build/test-runs/<second_traffic_id> --compare --output build/ride-compare.json
python -m tools.gameplay_tests.ride_world build/test-runs --all --output build/ask-for-ride.html
```

In **Physics replay**, select **V2 · Two axles**. **Show both** adds the other model in orange. The selected model is pink and the recording is dashed green. Both error jumps follow the selected model and slope option. For a direct comparison, append `#run=6bc1d203&frame=941&view=physics&ms=3000&model=axles&compare=1`. V1 remains the default. Neither model controls the game.

`SimulateAxles(AxleState, ControlInput, const AxlePhysics&, dtSeconds)` returns the entire next state by value. Call `AdmiralAxlePhysics()` for the calibrated parameters. Besides the V1 fields, state includes rightward velocity, gear and grip per axle. Replay initializes these from the starting observation only. It combines the two wheels on each axle using the higher state code. Older recordings lack gear and wheel telemetry: speed initializes the gear and brake demand above static grip implies a locked axle while moving. Subsequent shifts, slip and lock follow the simulated motion. No future wheel, gear, pitch or velocity measurements enter predictive modes.

- Use separate upshift and downshift bands. Only four forward gears were measured. The 2→1 point (6.4 m/s) extrapolates the spacing between upshifts and downshifts. Reverse thrust interpolates the 60% and full-pedal measurements and cuts out above 11.354 m/s before the step, allowing overshoot.
- At axle coordinate `y`, rightward contact speed is `rightMps − y * yawRateRadS`. Rotate into the wheel frame; each axle requests cancellation of half the lateral slip per tick. The friction circle bounds the velocity change to `dt * 29.25 * axleShare`, reduced by 0.90 after sliding. The front axle receives 51% of grip, 52% of braking and all propulsion. Drive takes priority over lateral demand. Under combined braking and steering the requested vector scales to fit the circle. Locked wheels oppose contact velocity.
- Apply the summed impulses to velocity. The yaw rate increment is `−0.163 * sum(y * rightImpulse)` with the effective gain in m⁻². On the first ±0.11 rad step, 14.92 m/s² lateral acceleration and 4.22 rad/s² yaw acceleration at a 1.736 m lever arm give this ratio. Translate at the resulting world velocity, then rotate velocity into the updated body frame. The response is calibrated per game tick. Longer gaps are subdivided at 60 ms.
- The effective grade coefficient interpolates between 20 at zero pedal and 15.71 at full power. If the preceding history covers less than one wheelbase, the oldest available body pitch supplies the missing fraction of the grade estimate. This uses the resting pitch during launch when available. Suspension motion, changing slopes and GPS errors still affect predictions.

Controlled trials, p95 endpoint position error in metres across **all** complete starts:

| Trial | V1 at 1 s | V2 at 1 s | V1 at 3 s | V2 at 3 s |
|---|---:|---:|---:|---:|
| Brake pulses while turning | 1.805 | 0.088 | 3.269 | 0.697 |
| Fast steering | 1.227 | 0.063 | 11.527 | 0.586 |
| Strong steering | 3.724 | 0.140 | 25.829 | 0.792 |
| Reverse, full | 3.969 | 0.163 | 21.012 | 0.373 |
| Shift cycle | 0.157 | 0.157 | 0.769 | 0.741 |
| Uphill, full | 1.116 | 0.449 | 10.863 | 3.753 |
| Downhill, full | 0.434 | 0.459 | 5.070 | 4.927 |
| Earlier low-speed brake | 0.045 | 0.126 | 0.166 | 0.144 |

These trials informed the parameters. In the earlier low-speed brake trial the first brake tick lost only 26.325 m/s² after drag. There is no wheel telemetry for that run to establish why. A single measured rise also provides limited evidence for how the grade response varies with throttle.

Downtown comparison, three-second **moving** starts with GPS + surface speed, median / p95 position error in metres:

| Recording | Starts | V1 | V2 | Starts over 2 m, V1 → V2 |
|---|---:|---:|---:|---:|
| Junction `44192564` | 485 | 0.693 / 4.857 | 0.455 / 4.796 | 62 → 65 |
| Traffic `570d7e18` | 2,163 | 0.522 / 2.882 | 0.343 / 1.321 | 267 → 14 |
| Traffic `fd55b3f6` | 2,168 | 0.704 / 3.707 | 0.383 / 2.120 | 349 → 131 |

For `axles-*` modes, `improved` in the drift report counts windows with smaller position error than V1 using the same slope option. Other modes keep the original V1 held-grade reference. Pooled across these three every-tick recordings, V2 improved 3,349 of 4,816 GPS + surface windows. With held grade, pooled median / p95 fell from 0.910 / 7.096 to 0.596 / 6.451 m, but junction p95 increased from 7.154 to 7.340 m. The traces overlap and include impacts. At junction frame 556 even V2 with GPS + surface speed misses by 7.26 m. The model omits collisions, suspension, separate left/right wheels and changes of road material. Handbrake still approximates full service braking. These results measure the response to known controls; they do not establish closed-loop driving performance.

### C++ path generation and replay

```powershell
python -m tools.gameplay_tests.ride_world build/test-runs --all --output build/ask-for-ride.html
python -m tools.gameplay_tests.ride_world build/test-runs/<run_id> --paths
python tools/test.py --native ask-for-ride
```

The first command creates one standalone HTML file with a recording picker. Each recording is compressed separately and decompressed by the browser when selected. The picker remembers each recording's frame during the session. Use the frame number box to jump, or append `#run=a065bf2b&frame=328` to the URL to open the stopped-car example. The second command writes an individual `paths.html` next to `world.html`. Both use the repository's LLVM-MinGW toolchain to build the optimized 32-bit replay executable. Opening the finished page requires only a modern browser with `DecompressionStream` support for the combined file.

The default **Local lattice** shows alternatives through the nearby scene. Click a curve or use the selector to inspect footprints, length, peak sampled absolute curvature, minimum radius and gaps. Click empty space to see all paths. **Lattice** shows cross-section samples and the connections tested between them. The dashed graph links connect sample centers; the solid candidate curves show actual spline geometry. Pink indicates current traffic occupancy, red indicates fixed obstructions and grey indicates a steering or geometry rejection. **GPS** toggles the route and match. **Recorded motion** adds the ride's velocity arrow and a dashed trace of up to 3.5 seconds of subsequent recorded positions. Playback always advances through the recording.

`GenerateLocalPaths` and `BuildLattice` in `local_paths.cpp` use the same search. `BuildLattice` also returns the graph for diagnostics. They project nearby objects, vehicles and pedestrians onto up to four cross-sections along the GPS lane guide, typically 13 m apart. The search adds samples in gaps between expanded obstacles, in adjacent lanes and on the inside and outside of bends. Quintic splines connect the layers. A branch must satisfy the sampled curvature limit from the steering lock and wheelbase, and clear the fixed collision proxies. Sampling is at most 0.5 m apart. The reported gap is the minimum sampled separating-axis distance between upright boxes, capped for display at 4 m. These are geometric approximations; missing scenery, overhanging meshes, narrow gaps, vehicle tilt and contact between samples can affect results.

The lattice treats driverless or abandoned vehicles moving below 0.25 m/s as fixed obstacles, using the same parked-car rule as prediction. If the normal clearance leaves no forward path, the lattice retries with a 5 cm margin and preserves the original stop option. Moving vehicles and queued drivers can still leave the center path available as a conditional follow option.

The yellow stop marker is a possible endpoint before the first obstruction. A stop does not establish that braking can reach it. Lateral options avoid the current traffic footprints. The generator keeps up to three distinct paths on each side, favoring a return toward the lane with limited lateral movement. It can return an empty set if the sampled forward connections fail or the GPS clears. There is no final driving decision, velocity prediction or reverse recovery here. Paths can encroach on the opposing lane or leave the road; the recording does not identify safe pavement or sidewalks.

Local JSON settings are `clearance_m` (default 0.35), `roadside_m` (default 5.4 per side beyond the outer guide; zero disables this extra search), and `local_preview_m` (default 48, capped at 60 m to match object coverage). With no `solids.json`, the replay uses the coarser object bounds. `--refresh` needs the managed instance referenced by the run summary.

`world_snapshot.h` owns the native snapshot values. `path_generation.h` defines the replaceable `PathGenerator` function signature in `askride::planning`:

```cpp
CandidatePaths GeneratePaths(const WorldSnapshot& world, const GenerationConfig& config);
```

Each call returns fresh values. The function reads no game memory, clock, files, caches, previous decisions or random numbers. `ride_paths.py` and `ride_paths.cpp` handle the binary replay protocol and timing outside the generator. Timing covers one native call, excluding transport and drawing. The playable driver does not call the generator.

The **Steering fan** comparison (`GeneratePaths` in `path_generation.cpp`) uses only the ego vehicle and explicit configuration. It works with cleared GPS. It integrates a planar kinematic bicycle at the rear axle, then transforms back to the vehicle model origin to draw the footprint. The rear axle comes from the model's wheel positions, falling back to half a wheelbase behind the origin. A missing wheelbase or steering lock yields no candidates. Travel is backward if signed body speed is below −0.5 m/s, forward otherwise. The horizon is 3.5 seconds of horizontal speed clamped to 30–120 m. Samples report model XYZ at constant elevation, body heading, signed rear-axle curvature and positive rear-axle travel distance in 0.5 m increments plus the endpoint.

Initial curvature is `tan(steerRad) / wheelbaseM` with steering clamped to lock. Each candidate smoothly unwinds the current steering while introducing a different curvature profile. The default set contains one unwind, four turns per side, two S-shaped shifts per side and one out-and-back maneuver per side. Opposite steering pulses restore the heading of the unwind path. The pulse angles are nominal; steering limits or the preview horizon can shorten them. `PathId` identifies the family and signed variant (+ left steering, − right). The 4.2 rad/s steering rate is an experimental setting based on the existing driver's default, assuming constant speed with a 2 m/s floor for departure. This model does not simulate grip, braking, slip, terrain or collision response.

`GenerateSplinePaths` in `spline_paths.cpp` connects the vehicle to GPS lane guides with quintic Hermite curves. It uses forward lanes, offsets of 0 and ±0.75 m and joins at 10, 16 or 22 m. It follows changes in road elevation, clamps lane indices at merges, and requires a road match and lane data. Its ID identifies lane, offset step and join slot. Neither generator scores or selects paths, remembers previous choices or issues commands. Both can produce trajectories through obstacles. The HTML stores relative XY (2 cm increments), heading and summaries.

For comparisons, save a JSON file such as `{"spacing_m":0.25,"steer_rate_rad_s":3,"turn_degrees":[10,25,45,80],"shift_degrees":[10,22],"avoid_degrees":25}`. Shared settings include `preview_seconds`, `min_preview_m` and `max_preview_m`. `lateral_step_m` and `transition_m` apply to GPS splines. Use `--config` or `--source` independently or together. An alternate translation unit must implement the same `GeneratePaths` signature; the viewer then shows that implementation alone. Use separate output names to keep both experiments:

```powershell
python -m tools.gameplay_tests.ride_world build/test-runs/<run_id> --config experiment.json --output build/tuned.html
python -m tools.gameplay_tests.ride_world build/test-runs/<run_id> --source alternative.cpp --output build/alternative.html
```

### Diagnosing a stop

Run `python tools/test.py --diagnose build/test-runs/<run_id>`. For a stall (below 1 m/s for a second) or an interrupted ride, `stop` shows the last such event, the six nearest entities and their positions over the preceding two game seconds. Inspect `timeline.jsonl` for the whole ride, sampled about every 250 game ms.

Run `python -m tools.gameplay_tests.traffic_map build/test-runs/<run_id>` to write `stop.svg` beside the timeline. Forward is up. The diagram shows relative positions, motion trails, the pursuit target and world rays. Symbols approximate vehicle size. A change in `driver_seated`, `driver_state` or `driver_health` can distinguish a driver leaving the car from a navigation failure.

- `nearby` covers vehicles and live on-foot pedestrians within 38 m horizontally and 6 m vertically. `ahead`, `right` and `dz` are relative metres; `rel_fwd` and `rel_right` are relative m/s. Track a person or vehicle by kind and pool handle. `heading` is in radians.
- `AskForRideGetPlannerStateV1` reports live planner status, candidate and world-snapshot counts, selected path/profile and target speed. The V1 ride-state layout remains stable; its retired recovery fields are reserved and always zero.

Historical comparison before the live planner: the previous driver completed 2/5 rides (78.6 s and 94.5 s). A trial that predicted overlapping crossing times 2–3 seconds ahead completed 1/5 (79.2 s) and was reverted. Five of the seven failures clustered around the turn from `(1769, -1470)` to `(1749, -1438)`. These small batches are diagnostic, not estimates of the overall success rate.
