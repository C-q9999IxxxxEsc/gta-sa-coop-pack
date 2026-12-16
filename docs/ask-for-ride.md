# Ask for Ride (`AskForRide.asi`)

`ask-for-ride` is a sub-mod for **Pedestrian Robbery & Talk** (`ped-robbery`, `PedRobbery.asi`).
`PedRobbery.asi` provides the driver targeting interface, bottom-right RDR2-style HUD, speech/subtitles, and SA:COOP ped ownership handoff; `AskForRide.asi` owns the passenger ride state machine and an autonomous direct-physics driving controller powered by the verified GPS road route.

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
- **`nearestRoadPoint`**: queries the nearest valid drivable road node (`GpsLogic::SelectStartRoadNode` / `IsValidRoadNode`) and road-link heading for emergency stuck repositioning.
- **`setControlOverride` / `clearControlOverride`**: installs a short-TTL (250 ms) override inside `Vehicles.cpp`'s existing hook on `CCarCtrl::SteerAICarWithPhysics` (`0x437C20`), writing `CVehicle::m_fSteerAngle` (`+0x494`), `m_fGasPedal` (`+0x49C`), `m_fBrakePedal` (`+0x4A0`), and `bIsHandbrakeOn` (`+0x428` bit 5) directly inside GTA's physics loop without fighting GTA's stock AI. The 250 ms TTL ensures hot-reloads or crashes never leave a vehicle stuck under stale controls.

## Autonomous Driver AI (`driver_ai.h` / `driver_ai.cpp`)

`AskForRide.asi` runs a direct-physics controller with a stock SCM fallback if the control bridge is unavailable:

1. **Pure Pursuit path tracking (`ComputePurePursuit`)**
   - Projects the vehicle onto the verified GPS road polyline, applies a configurable right-hand lane offset (`LaneOffsetMeters`, tapered smoothly to `0` over the final 35 m), and selects a speed-adaptive lookahead point $L_d = \text{clamp}(L_{\min} + 0.50 v, L_{\min}, L_{\max})$.
   - Computes curvature $\kappa = 2 \cdot \text{localLeft} / L^2$ and steering angle $\delta = \text{atan}(W \cdot \kappa)$ in GTA SA 1.0 US's verified sign convention (`+` = left, `-` = right), rate-limited and clamped to the vehicle's actual `tHandlingData::m_fSteeringLock` (`+0xA0`).
2. **Speed Controller (`ComputeTargetSpeed` + `ComputeLongitudinalControl`)**
   - Caps target speed using the minimum of: user cruise speed (`Normal` / `Hurry`), proactive cornering speed $\sqrt{a_{\text{lat,max}} / \kappa_{\max}}$ scanned along upcoming 3-point Menger road curvature, smooth arrival braking ramp inside 55 m, and obstacle speed caps.
   - Attenuates throttle under heavy steering to prevent RWD corner spinouts, modulates service brakes cleanly without locking the handbrake at speed, and engages the handbrake once stationary.
3. **Obstacle Avoidance (`EvaluateObstacles`)**
   - **Static pitch-aware lidar whiskers**: 5 forward rays (`0°`, `±15°`, `±38°`) and 2 rear rays (`±162°`) via `CWorld::ProcessLineOfSight` (`0x56BA00`) with `vehicles = false`, `CWorld::pIgnoreEntity` (`0xB7CD68`) ignoring self, and slope filtering (`IsDrivableGroundHit` ignoring uphill pavement normals `normal.z > 0.62` on San Fierro hills) detect static walls, buildings, poles, trees, and barriers, braking before impact and biasing steering away from curbs/walls.
   - **Dynamic entity scanner & lane-shift overtaking**: checks `PedPool` and `VehiclePool` for pedestrians, traffic in the passing lane and cars closing from behind. The controller checks the initial lane change separately from the space alongside the queue, holds the offset while passing and merges after clearing traffic.
4. **Intersection decisions and local path planning (`traffic_plan.cpp`)**
   - Every 120 game ms, preview 20–50 m along the lane in 2 m steps. A change of heading over 12 m signals an approaching turn. Slow before it, check room on the exit, commit when clear and finish the turn. On straight roads, approaching cross traffic can also trigger a yield. This estimates conflicts from road geometry and nearby movement; it does not read traffic signals.
   - Compare staying in lane with moving left or right from the car's actual position. Check nearby traffic, pedestrian motion, side rays, closing traffic from behind, and available distance before the next obstruction. Penalize larger shifts, avoid changing sides mid-pass and suppress new passes in tight turns. The winning offset feeds Pure Pursuit; immediate braking remains active every frame.
5. **Multi-stage Stuck Recovery Watchdog (`StepAutonomousDriver`)**
   - A planned queue or yield gets up to 9.5 s normal / 6.5 s Hurry before the stuck timer runs. Other brief moving conflicts get 1.4 s / 0.5 s. Check both rear world rays and approaching vehicles and pedestrians before and during a reverse.
   - **Stage 1 (`Reversing`)**: backs up (`gas = -0.72`) turning opposite the open side so the nose swings toward free space (stopping early if rear whiskers detect an obstacle).
   - **Stage 2 (`ForwardSwing`)**: pulls forward gently with counter-steer to clear the blockage before handing back to Pure Pursuit.
   - **Stage 3 (`EmergencyReposition`)**: if flipped upside down (`up.z < 0.30` for 1.3 s) or trapped across repeated recovery cycles, repositions onto the next GPS road node / `nearestRoadPoint` via `SET_CAR_COORDINATES` (`0x00AB`) + `SET_CAR_HEADING` (`0x0175`), zeroes linear/angular velocity, and resumes driving. Ground lookup starts just above the selected road node to avoid landing on a bridge overhead.

## Ride states, controls & configuration

Configured via `scripts/AskForRide.ini` (`[General]`, `[DriverAI]`, and `[Keys]`):

| Phase | HUD status | Controls (with default `HOST` keys) |
|---|---|---|
| `Boarding` | `BOARDING` | `[X]` Cancel Ride |
| `WaitingForWaypoint` | `SET DESTINATION` | `[ESC]` Mark Spot on Map, `[X]` Get Out |
| `Driving` | `EN ROUTE <m>` / `HURRY <m>` / `RECOVERING <m>` | `[Y]` Hurry Up! / Slow Down, `[N]` Pull Over, `[ESC]` Change Map Marker, `[X]` Stop & Get Out |
| `PulledOver` | `PULLED OVER` | `[N]` Resume Ride, `[ESC]` Change Map Marker, `[X]` Get Out |
| `Arrived` | `ARRIVED` | `[ESC]` Mark New Destination, `[X]` Get Out |
| `Exiting` | `STOPPING` | Holds vehicle strictly braked until CJ steps out, then hands driver back to ambient traffic |

## Coexistence with Waypoint Auto-Clear (#20)

`AskForRide.asi` reads the map waypoint (`FrontEndMenuManager + 0x2C`, `CRadar::ms_RadarTrace`) read-only. When `Waypoint.cpp` auto-clears the custom map waypoint on arrival, `ClassifyWaypointState()` recognizes disappearance within `WaypointAutoClearGraceRadius` (default `45.0` m) as arrival and smoothly stops the vehicle instead of treating it as a manual waypoint cancellation.

## Live regressions

Run from the checkout with a managed instance and free-roam save:

- `python tools/test.py waypoint/san-fierro-airport-decks --game` — keep one waypoint while moving the car from the access road to the expressway and back at `(-1510.375, -290.625)`. The route must start at area 25 nodes `746 → 409 → 746`, holding each selection through a GPS refresh. A second pin on the expressway must survive passing underneath and clear on the upper road.
- `python tools/test.py ask-for-ride/dense-traffic --game` — in Hurry mode, pass eight staggered cars on Grove Street, merge and reach the open stretch 32 m beyond the queue within 8.5 game seconds at 14 m/s or more. The probe checks vehicle health, clearance, GPS stability, minimum speed and recovery counters.

### Ambient traffic benchmarks

`python tools/test.py ask-for-ride/downtown-junction --game --benchmark`

Isolate the uphill ramp and two consecutive turns on the Downtown route. Start westbound on the lower road at `(1890, -1498)` and drive to `(1640.625, -1440.875)`. Check the GPS approach, then require visits within 12 m of `(1769, -1470)` and `(1749, -1440)` in order on the upper street. The ride has 35 game seconds to arrive, with a 12 s no-progress cutoff. Require four distinct moving ambient vehicles including one approaching across the ride's path. The process limit is 95 s and the batch limit is five minutes.

`python tools/test.py ask-for-ride/downtown-traffic --game --benchmark`

Take a Hurry ride from the northbound approach at the Grove Street junction (`2344.625, -1643.5`) to Downtown LS (`1342.5, -1280.75`, about 1.07 km in a straight line). GTA generates traffic at a 1.75 car density multiplier with normal pedestrians. A successful ride must encounter at least ten distinct moving ambient vehicles within 35 m, including one approaching across the car's path, and enter the ride's Arrived phase at the marked junction. The 31 m position check allows for the game's 30 m waypoint auto-clear and one tick of travel.

The timer starts when driving begins. Fail after 120 game seconds, 20 seconds without getting at least 8 m closer to the pin, any emergency reposition, or health below 700. The runner reloads the plugin and resets the fixture between attempts in the same game, with a 190 s process timeout per run and a 12 minute batch budget. A clean gameplay failure counts against the score; a setup problem, lost process or incomplete cleanup aborts the batch. Four of five must pass. Omit `--benchmark` for one run.

Both scenarios use the same density, Hurry mode, health and reposition checks, and 4/5 scoring. `benchmark.json` in the first attempt's artifact directory lists all attempts and the median time of successful arrivals. Damage events count health losses separated by more than 500 ms (a proxy for impacts); passes count nearby same-direction cars observed ahead and then behind. Ambient traffic varies between runs.

### Diagnosing a stop

Run `python tools/test.py --diagnose build/test-runs/<run_id>`. For a stall (below 1 m/s for a second), entry into reverse, or an interrupted ride, `stop` shows the last such event, the six nearest entities and their positions over the preceding two game seconds. Inspect `timeline.jsonl` for the whole ride, sampled about every 250 game ms and at stall and recovery transitions.

Run `python -m tools.gameplay_tests.traffic_map build/test-runs/<run_id>` to write `stop.svg` beside the timeline. Forward is up. The diagram shows relative positions, motion trails, the pursuit target and world rays. Symbols approximate vehicle size. A change in `driver_seated`, `driver_state` or `driver_health` can distinguish a driver leaving the car from a navigation failure.

- `nearby` covers vehicles and live on-foot pedestrians within 38 m horizontally and 6 m vertically. `ahead`, `right` and `dz` are relative metres; `rel_fwd` and `rel_right` are relative m/s. Track a person or vehicle by kind and pool handle. `heading` is in radians.
- The optional `AskForRideGetProbePlanV1` export adds `rays` (left outer, left inner, centre, right inner, right outer, rear left, rear right), the Pure Pursuit aim point, requested `shift` and actual commanded `lane_shift` in metres (negative left). `decision`: 0 cruise, 1 approach, 2 yield, 3 commit, 4 clear, 5 queue, 6 recovery.
- `candidates` lists lane, left and right as `[free metres, conflict]`. Conflict codes: 0 clear, 1 traffic, 2 crossing, 3 pedestrian, 4 wall, 5 rear traffic, 6 bend or too little route. `100` means no detected constraint within the preview. The original ASI can still be compared with `--asi PATH`; it lacks the planning export.

Initial comparison: the existing driver completed 2/5 rides (78.6 s and 94.5 s). A trial that predicted overlapping crossing times 2–3 seconds ahead completed 1/5 (79.2 s) and was reverted. Five of the seven failures clustered around the turn from `(1769, -1470)` to `(1749, -1438)`. Inspect queueing and recovery there before tuning the deadline. These small batches are diagnostic, not estimates of the overall success rate.
