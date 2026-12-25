# Self-driving (`SelfDriving.asi`)

Drives a car along the GPS route to the map waypoint, using the car's real handling. It works
from the driver's seat, and [Ask for Ride](ask-for-ride.md) uses it to drive passengers.

- [Planner](self-driving-planner.md): how the car decides where to go.
- [Tools](self-driving-tools.md): recording, replay, simulation and the viewer.
- [Vehicle model](self-driving-physics.md): the axle model and its calibration.

## Driving your own car

Set a pause-map waypoint while driving a car or monster truck. Release the driving controls
and press **I** to start. Press **Y** to change pace, or **I** again to take over.
Steering, pedals, handbrake, exit, losing control of the car or clearing a distant waypoint
also ends the trip. At arrival the planner brakes to a stop before disengaging.
When no open road leads to the waypoint, it drives up to the closed road, stops there and says so. The route is
grey from there on.
While cruising slowly past people, **Y** also greets them if Pedestrian Robbery is on; change either
key if that gets in the way.

If a recording is running when you take over, it continues for 10 seconds with your own driving, so
the moment that made you step in is on file. See [recording](self-driving-tools.md#capture-and-replay-rides).

## Settings

`scripts/SelfDriving.ini` is preserved on update. Missing settings use the defaults below; unknown settings are ignored.

`ConfigVersion` at the top records which defaults the file came with. When a shipped default changes, loading
an older file replaces values still at the old default and keeps the ones you edited. Settings that were in
`AskForRide.ini` before the mods were split move here the same way the first time the game starts.
To change a shipped default, raise `kConfigVersion` in `config.h` and list the old value in `config.cpp`.

| Setting | Default | Purpose |
|---|---:|---|
| **General** | | |
| `Enabled` | `1` | Load the mod. |
| `ArrivalRadius` | `18.0` | Distance from the waypoint that counts as arrived, in metres. Also used by passenger rides. |
| `WaypointAutoClearGraceRadius` | `45.0` | A waypoint that disappears within this distance counts as arrival, in metres. |
| **Planner** | | |
| `DebugLogging` | `0` | Arm recording when the plugin loads. |
| `MaxLogMiB` | `256` | Maximum size of each `.ride` file, in MiB (1–1024). |
| `HardPredictedCollisions` | `0` | With `1`, reject paths that conflict with predicted traffic. With `0`, only charge a cost. |
| `ForecastStops` | `1` | Expect other cars to stop at red and yellow lights and behind the car in front. The AI driver itself does not stop at red. |
| `ForecastTurns` | `0` | Experimental. With `1`, expect other cars to take the turn the game has chosen for them, up to their next road point. |
| `HardStaticObstacles` | `1` | Reject paths whose swept volume hits sampled static collision geometry. |
| `HardTrackingCutoff` | `1` | Reject peak tracking error above 3 m. With `0`, charge 0.10 per excess metre instead. |
| `PreviousTailPenalty` | `0.03` | Extra cost for continuing the previous trajectory. |
| `LaneCenteringWeight` | `0.25` | Cost of lateral deviation from the preferred lane. The opposing-lane cost is separate. |
| `OpposingLaneWeight` | `3.00` | Extra cost of driving on the oncoming side. |
| `DynamicRiskBufferMeters` | `0.55` | Extra clearance around predicted vehicles and pedestrians, in addition to prediction uncertainty. |
| `DynamicRiskWeight` | `4.50` | Weight of the cost for entering that buffer (`dynRisk`). |
| `ComfortWeight` | `0.025` | Weight of acceleration, jerk, lateral acceleration and rapid steering (`comf`). |
| `SpeedWeight` | `4.00` | Weight of the shortfall below the requested speed (`spd`). |
| `ProgressWeight` | `12.00` | Reward for distance travelled along a candidate path (`prog`). |
| `StaticBufferWeight` | `1.00` | Weight of the soft static-obstacle clearance cost (`stBuf`). |
| `ReplanIntervalMs` | `75` | Time between plans. Controls still refresh every tick. |
| `HorizonSeconds` | `1.85` | How far ahead trajectories are rolled out. |
| `PredictionRangeMeters` | `100.0` | Range for sampling and predicting traffic. |
| `NormalSpeedMps` | `18.0` | Requested speed. |
| `HurrySpeedMps` | `45.0` | Requested speed in Hurry. The axle model extrapolates above 31.3 m/s. |
| `MaxLateralAccelMps2` | `11.5` | Cornering limit. |
| `MaxAccelerationMps2` | `9.0` | How hard plans may accelerate. The engine still sets the real limit. |
| `RoadsideSearchMeters` | `6.5` | Search distance beyond the outer lane guides. |
| `RoadsideCandidateOffsetMeters` | `2.0` | Position of the extra shoulder and oncoming-side candidates. |
| `HardVehicleMarginMeters` | `0.15` | Hard margin to vehicles, when predicted collisions are hard. |
| `HardPedMarginMeters` | `0.40` | Hard margin to pedestrians, when predicted collisions are hard. |
| `FollowCrossTrackGain` | `0.80` | Steering response to lateral error. |
| `FollowHeadingGain` | `1.05` | Steering response to heading error. |
| `FollowSpeedKp` | `3.8` | Pedal response to speed error. |
| **Keys** | | |
| `AutoDriveKey` | `I` | Start or stop AI driving. `OFF` disables it. |
| `HurryKey` | `Y` | Change pace while the AI drives your car. |
| `DebugLoggingKey` | `F6` | Start or stop a recording. `OFF` disables it. |

THREAD, manoeuvres and clearance recovery use stricter traffic checks than ordinary driving. See
[driving modes](self-driving-planner.md#driving-modes).

## Using it from another mod

[self_driving_api.h](../modpack/mods/self-driving/self_driving_api.h) is a small C interface, exported as
`SelfDrivingGetApiV1`. Call `drive` every tick with the vehicle handle and target; when `inControl` comes back 0,
end the trip. `release` gives the car up, and the caller decides what its driver does next. One car is
driven at a time. The module can be hot-reloaded, so check `running` before use and look the export up again when it returns 0.
`SelfDrivingGetPlannerStateV1` exposes planner status for live tests.

## Co-op GPS & Physics Drive Bridge (`CoopGetVehicleDriveApiV1`)

Defined in [src/client/shared/api/VehicleDriveApi.h](../src/client/shared/api/VehicleDriveApi.h) and implemented in [Gps.cpp](../src/client/features/waypoint/Gps.cpp) and [Vehicles.cpp](../src/client/entities/vehicle/Vehicles.cpp):

- **`copyWaypointRoute` / `planRoadRoute`**: copies 3D points of the GPS route. `RoadTable.cpp` reads all 64 `nodes*.dat` from `models\gta3.img` once, then computes the seconds to the pin for every directed road segment, once per pin (about 8 ms, on its own thread). Turns and turning round cost time, so routes avoid zigzags. A route is read out of this table and does not depend on which roads the game has loaded. The GPS remembers the segment the car is on and leaves it only when the car is more than 25 m away or another road saves 5 s (`RoadNetwork::Locate`). This is the only place that keeps a route stable: the driver follows the latest GPS route and restarts its planner only when that route really changes (`ContinuesRoute`). If the files cannot be read, or the roads the game loads differ from them (a road mod), the GPS falls back to A* over the loaded roads in `ThePaths` (`0x96F050`), drops the table's route and logs a warning. The radar and driver both interpolate road elevation at the car's position, and a road more than 3.5 m above or below the car does not count as the one it is on. Map pins only specify XY; when two roads overlap exactly, place the pin a little farther along the intended road.
- **Closed roads**: [RoadClosures.h](../src/client/features/waypoint/RoadClosures.h) lists lines across the road: the airport gates, which `main.scm` opens near a player with a flying skill (stat 223) of 180 or more (the main San Fierro gate also while `$7200` is 1, set by "Mike Toreno"), and the roadblocks round the locked cities, which exist while the IPL files `BARRIERS1` and `BARRIERS2` are loaded. From inside, a gate opens for everyone (`APGATE`), so its line closes only the way in. Crossing a closed line costs 10,000 s, so a route does it only when there is no other way. The route then ends 6 m before a gate or 20 m before a roadblock, with a `reach` of `kRoadClosed`. Barriers and gates that exist only during a mission are not in the list.
- **Script switches**: `SWITCH_ROADS_OFF` takes away a road's ambient traffic and does not block it, and missions use it where the player has to go. The GPS replays the game's own list (`ThePaths` `+0x3568`, 28 bytes each) on the whole map and counts such roads at 8 m/s, like the map's own quiet roads (dead ends stay at 5 m/s). A switch runs on from the nodes in its box along the road, without the junctions at its ends (`0x15646A0`; gta-reversed includes them by mistake). The table is made again when a gate, a roadblock or the list changes.
- **Road search marks**: the nearest-node search clears and sets `0x200` in `CPathNode` flags (1.0 US `0x44F926`, `0x44F9C9`, `0x44FA96`, `0x44FB3B`). This temporary marker can persist around the player. Rejecting marked nodes put the junction pickup on the opposite carriageway about 18 m away. GPS ignores the marker while still filtering water, parking and roadblocks.
- **`setControlOverride` / `clearControlOverride`**: for NPC drivers, installs a short-TTL (250 ms) override inside `Vehicles.cpp`'s existing hook on `CCarCtrl::SteerAICarWithPhysics` (`0x437C20`), writing `CVehicle::m_fSteerAngle` (`+0x494`), `m_fGasPedal` (`+0x49C`), `m_fBrakePedal` (`+0x4A0`), and `bIsHandbrakeOn` (`+0x428` bit 5) directly inside GTA's physics loop without fighting GTA's stock AI. The 250 ms TTL ensures hot-reloads or crashes never leave a vehicle stuck under stale controls. After a frame longer than that, the next command is accepted again; only real driver input ends the player's trip.

The separate `CoopGetPlayerDriveApiV1` export uses the same API layout. GTA 1.0 US calls
`CAutomobile::ProcessControlInputs` (`0x6AD690`) through the virtual call at `0x6B4CD4`.
The hook lets GTA process inputs first, then applies the command only while the local player
remains the driver of the same owned car. Manual input and forced braking take priority.

GTA also narrows a player driver's steering at speed, after that hook: about a third of the angle is left at 28 m/s.
NPC drivers are exempt. [PlayerSteering.h](../src/client/entities/vehicle/PlayerSteering.h) replaces that one
multiplication (`0x6B2A2E`) and skips it only on a tick where the hook applied our command, so the wheels get the
requested angle up to the steering lock, as with an NPC driver. Manual driving keeps GTA's reduction.

Passenger rides and driver-seat AI both need the bridge. Without it the request is refused with a message.
If the game rejects a command mid-trip, the trip ends.

## Live tests

`python tools/test.py self-driving/driver-seat --game` seats the player in San Fierro, starts AI driving, takes over,
checks that recording continues for 10 seconds, starts again and checks that the car stops at the waypoint.
`self-driving/boxed-in` starts between two occupied cars, bumper to bumper, and checks that the car pushes its way out.
`waypoint/closed-roads` checks the route to the San Fierro airfield with the gate shut and open, and round a street a
script switches off.
Rides with NPC drivers are covered by the [Ask for Ride cases](ask-for-ride.md#live-regressions).
