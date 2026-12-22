# Ask for Ride (`AskForRide.asi`)

`ask-for-ride` is a sub-mod for **Pedestrian Robbery & Talk** (`ped-robbery`, `PedRobbery.asi`).
`PedRobbery.asi` provides the driver targeting interface, bottom-right RDR2-style HUD, speech/subtitles, and SA:COOP ped ownership handoff. `AskForRide.asi` owns the passenger ride states. [`SelfDriving.asi`](self-driving.md) drives the car.

## Mod dependency & decoupling

- Declared in [modpack/mods/ask-for-ride/mod.json](../modpack/mods/ask-for-ride/mod.json) with `"dependsOn": ["ped-robbery", "self-driving"]` and `"defaultEnabled": true`.
- Disabling `ask-for-ride` leaves `PedRobbery.asi` fully functional without any ride prompts (falling back to `"Wave On"` / `"Farewell"`).
- Disabling `ped-robbery` or `self-driving` in the launcher or CLI automatically disables `ask-for-ride`; enabling `ask-for-ride` automatically enables both. `self-driving` works without the other two.

## PedRobbery Extension API (`PedRobberyGetHostApiV1`)

The versioned C ABI lives in [modpack/mods/ped-robbery/ped_robbery_api.h](../modpack/mods/ped-robbery/ped_robbery_api.h). No C++ STL containers or heap allocations cross the DLL boundary.

- **Host export**: `PedRobbery.asi` exports `PedRobberyGetHostApiV1(uint32_t size, uint32_t version)` returning `const pedrob::api::HostApi*`.
- **Lazy binding & load-order independence**: `AskForRide.asi` never calls into `PedRobbery.asi` from `DllMain`. Instead, it binds on its main-thread tick (`TickHostBinding`), checking `PedRobbery.asi` first and falling back to `CreateToolhelp32Snapshot` for `DevHotReload.asi` shadow-copied `PedRobbery.*.dll` binaries.
- **Bidirectional hot-reload safety**:
  - When `AskForRide.asi` reloads, `HotReloadShutdown()` releases any active driver back to ambient traffic (`release` + `CAR_WANDER_RANDOMLY`) and calls `host->unregisterExtension(token)`.
  - When `PedRobbery.asi` reloads, `ShutdownInteraction()` calls `ext->onHostShutdown()` on all extensions before unloading, so `AskForRide.asi` drops its cached `HostApi*` and re-binds cleanly on the next tick.
  - When `SelfDriving.asi` reloads, the active ride ends and the driver returns to traffic.

## Settings

`scripts/AskForRide.ini` is preserved on update. Missing settings use the defaults below; unknown settings are ignored.
Speeds, arrival distance and recording are in [`SelfDriving.ini`](self-driving.md#settings).

| Setting | Default | Purpose |
|---|---:|---|
| **General** | | |
| `Enabled` | `1` | Load the mod. |
| `BoardingTimeoutSeconds` | `14.0` | Time allowed to reach the passenger seat. |
| `AllowCops` | `0` | Let police officers accept rides. |
| `AllowRivalGangs` | `0` | Let rival gang drivers accept rides. |
| **Keys** | | |
| `AskRideKey` | `HOST` | Ask for a ride. `HOST` uses the matching PedRobbery key. |
| `HurryKey` | `HOST` | Toggle Hurry. |
| `PullOverKey` | `HOST` | Pull over or resume. |
| `ExitKey` | `HOST` | Cancel, or stop and get out. |

## Ride states and controls

| Phase | HUD status | Controls (with default `HOST` keys) |
|---|---|---|
| `Boarding` | `BOARDING` | `[X]` Cancel Ride |
| `WaitingForWaypoint` | `SET DESTINATION` | `[ESC]` Mark Spot on Map, `[X]` Get Out |
| `Driving` | `EN ROUTE <m>` / `HURRY <m>` | `[Y]` Hurry Up! / Slow Down, `[N]` Pull Over, `[ESC]` Change Map Marker, `[X]` Stop & Get Out |
| `PulledOver` | `PULLED OVER` | `[N]` Resume Ride, `[ESC]` Change Map Marker, `[X]` Get Out |
| `Arrived` | `ARRIVED` | `[ESC]` Mark New Destination, `[X]` Get Out |
| `Exiting` | `STOPPING` | Holds vehicle strictly braked until CJ steps out, then hands driver back to ambient traffic |

## Coexistence with Waypoint Auto-Clear (#20)

`AskForRide.asi` reads the map waypoint (`FrontEndMenuManager + 0x2C`, `CRadar::ms_RadarTrace`) read-only. When `Waypoint.cpp` auto-clears the custom map waypoint on arrival, `ClassifyWaypointState()` recognizes disappearance within `WaypointAutoClearGraceRadius` from `SelfDriving.ini` (default `45.0` m) as arrival and smoothly stops the vehicle instead of treating it as a manual waypoint cancellation.

## Live regressions

Run from the checkout with a managed instance and free-roam save:

- `python tools/test.py waypoint/san-fierro-airport-decks --game` — keep one waypoint while moving the car from the access road to the expressway and back at `(-1510.375, -290.625)`. The route must start at area 25 nodes `746 → 409 → 746`, holding each selection through a GPS refresh. A second pin on the expressway must survive passing underneath and clear on the upper road.
- `python tools/test.py ask-for-ride/dense-traffic --game` — in Hurry mode, pass eight staggered cars on Grove Street, merge and reach the open stretch 32 m beyond the queue within 8.5 game seconds at 14 m/s or more. The probe checks vehicle health, clearance, GPS stability and minimum speed.

### Ambient traffic benchmarks

`python tools/test.py ask-for-ride/downtown-junction --game --benchmark`

Isolate the uphill ramp and two consecutive turns on the Downtown route. Start westbound on the lower road at `(1890, -1498)` and drive to `(1640.625, -1440.875)`. Check the GPS approach, then require visits within 12 m of `(1769, -1470)` and `(1749, -1440)` in order on the upper street. The ride has 35 game seconds to arrive, with a 12 s no-progress cutoff. Require four distinct moving ambient vehicles including one approaching across the ride's path. The process limit is 95 s and the batch limit is five minutes.

`python tools/test.py ask-for-ride/downtown-traffic --game --benchmark`

Take a Hurry ride from the northbound approach at the Grove Street junction (`2344.625, -1643.5`) to Downtown LS (`1342.5, -1280.75`, about 1.07 km in a straight line). GTA generates traffic at a 1.75 car density multiplier with normal pedestrians. A successful ride must encounter at least ten distinct moving ambient vehicles within 35 m, including one approaching across the car's path, and enter the ride's Arrived phase at the marked junction. The 31 m position check allows for the game's 30 m waypoint auto-clear and one tick of travel.

The timer starts when driving begins. Fail after 120 game seconds, 20 seconds without getting at least 8 m closer to the pin, any emergency reposition, or health below 700. The runner reloads the plugin and resets the fixture between attempts in the same game, with a 190 s process timeout per run and a 12 minute batch budget. A clean gameplay failure counts against the score; a setup problem, lost process or incomplete cleanup aborts the batch. Four of five must pass. Omit `--benchmark` for one run.

Both scenarios use the same density, Hurry mode, health and reposition checks, and 4/5 scoring. `benchmark.json` in the first attempt's artifact directory lists all attempts and the median time of successful arrivals. Damage events count health losses separated by more than 500 ms (a proxy for impacts); passes count nearby same-direction cars observed ahead and then behind. Ambient traffic varies between runs.

### Diagnosing a stop

Run `python tools/test.py --diagnose build/test-runs/<run_id>`. For a stall (below 1 m/s for a second) or an interrupted ride, `stop` shows the last such event, the six nearest entities and their positions over the preceding two game seconds. Inspect `timeline.jsonl` for the whole ride, sampled about every 250 game ms.

Run `python -m tools.gameplay_tests.traffic_map build/test-runs/<run_id>` to write `stop.svg` beside the timeline. Forward is up. The diagram shows relative positions, motion trails, the pursuit target and world rays. Symbols approximate vehicle size. A change in `driver_seated`, `driver_state` or `driver_health` can distinguish a driver leaving the car from a navigation failure.

- `nearby` covers vehicles and live on-foot pedestrians within 38 m horizontally and 6 m vertically. `ahead`, `right` and `dz` are relative metres; `rel_fwd` and `rel_right` are relative m/s. Track a person or vehicle by kind and pool handle. `heading` is in radians.
- `SelfDrivingGetPlannerStateV1` reports live planner status, candidate and world-snapshot counts, selected path/profile and target speed. The V1 ride-state layout remains stable; its retired recovery fields are reserved and always zero.
