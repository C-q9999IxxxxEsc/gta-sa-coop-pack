# Gasoline Mod — native co-op implementation spec

**Status:** Reverse-engineered from the original CLEO/CLEO+ source scripts (`Gasoline Mod` by ArtemQa146) and designed as a native C++ optional plugin (`Gasoline.asi`) for classic GTA San Andreas 1.0 US + SA:COOP.

Vehicles consume fuel based on engine state, speed, throttle input, and optional damage leakage. When a tank runs dry, the engine stalls until refueled at a ground gas station, boat dock, airport fuel zone, or with a portable fuel canister. **The vehicle's owning client simulates fuel consumption and engine cutoff; mirrors display synced fuel levels and preserve fuel seamlessly across ownership handoffs.**

See [how SA:COOP works](coop-architecture.md) and [gameplay test architecture](gameplay-test-architecture.md) for the core client, replication, and live testing architecture.

## 1. Reverse engineering of the reference mod

Reference package: `Gasoline Mod` by ArtemQa146 (CLEO + CLEO+ >= 1.2.0 + NewOpcodes + Audio).

| Source file | Lines | Role in original mod |
|---|---:|---|
| `CLEO/Gasoline Mod.txt` (`.cs`) | 1,817 | Main loop: vehicle fuel init/drain, engine stall/restart, pump/airport/boat detection, gradual refueling, HUD indicator, warning & refuel MP3 audio, static map blips, cheats (`GASOLINEQA`, `GASRELOAD`). |
| `CLEO/Gas Can.txt` (`.cs`) | 288 | On-foot canister purchase (`$150`) near pumps, HUD canister icon while driving, 2-second dual-key hold while stopped to refill to full. |
| `CLEO/Gas Close blip.txt` (`.cs`) | 396 | Low-fuel (`< 25%`) nearest gas station radar blip (`170 m..1000 m`, cleared below `150 m` or refuel). |
| `CLEO/GasStation.txt` (`.qa`) | 262 | Optional gas station refueling cutscene (mechanic ped or CJ dismount + camera pan + `GasStation.ifp` anim + `PetrolCanQ.dff`). |
| `CLEO/GasStationB.txt` (`.qa`) | 223 | Optional fuel canister pouring cutscene (CJ dismount + camera pan + `petrolB` anim + `PetrolCanQB.dff`). |
| `CLEO/GasStationBoat.txt` (`.qa`) | 151 | Marine refueling map blips and 3D world-space markers (`100 m` visibility) for boats and Vortex (`model 539`). |
| `CLEO/GasStationPlane.txt` (`.qa`) | 119 | Airport refueling map blips and 3D world-space markers (`200 m` visibility) for planes and helicopters. |
| `CLEO/Gasoline Mod.ini` | 81 | Gameplay, visual layout, canister key/icon, cutscene, and dynamic special-model IDs. |

### Observed behavior & constants

- **Fuel scale:** Integer `0..1000` (`Gas_full = 1000`), engine cutoff below `Gas_empty = 55`, low-fuel warning below `250` (`Gas_full / 4`), full-tank blink above `995`.
- **Initial fuel assignment:**
  - Free roam (`$ONMISSION == 0`): random integer in `[400, 1000]`.
  - On mission (`$ONMISSION != 0`, when `On Mission = 1`): random integer in `[750, 1000]`.
  - Parked/garage vehicles (`CVehicle + 0x428` byte `0` or `32` while player is on foot): initialized to `1000`.
- **Tracked vehicle subclasses** (`CVehicle::m_nVehicleSubClass` at `+0x594`):
  - `0` Automobile (`Car`), `1` Monster Truck (`Big Car`), `2` Quad (`Quad`), `3` Helicopter (`Helicopter`), `4` Plane (`Plane`), `5` Boat (`Boat`), `9` Bike (`Bike`).
  - Excluded: `6` Train, `7` Fake Heli, `8` Fake Plane, `10` BMX, `11` Trailer.
  - **Vortex (`model 539`)**: subclass is `4` (Plane), explicitly routed to the Boat refueling zones, boat stopped-speed threshold (`speed < 2.0`), and marine blips.
  - **Electric engines**: `CVehicle->m_pHandlingData (+0x384) -> m_transmissionData (+0x2C) -> m_nEngineType (+0x49) == 'E'` (`69`, e.g., Caddy, Baggage, Forklift). Renders battery icon instead of gas pump icon.
- **Consumption rule** (original `wait 0` loop):
  - Accumulates `timera` (ms) + `floor(speed) * 2` when `speed > 1.0` + `12` when `gasPedal == 1.0` + `Time / 10` when `Oil leaking mod = 1` and ground vehicle `health < 500`.
  - When `engineOn && timera > Time` (default `2000`): decrements fuel by `1` and resets `timera = 0`, or kills engine if `fuel < 55`.
- **Engine cutoff per subclass:**
  - Automobiles (`0`), Monster Trucks (`1`), Planes (`4`): `SetEngineOn(false)`.
  - Helicopters (`3`): writes `0.03f` to `CHeli + 0x84C` (`m_fHeliRotorSpeed`).
  - Bikes (`9`), Quads (`2`), Boats (`5`): `02D4` (`TURN_OFF_ENGINE`).
- **Refueling sources:**
  - **Ground pumps** (`5.0 m` vehicle radius; `3.0 m` on-foot canister purchase radius): static building model `3465` (scanned via `0x5693F0`) and undamaged dynamic `CObject` models `1686`, `1676`, `3465`, `1244`.
  - **4 Airport fuel zones** (`30.0 m` radius): Verdant Meadows `(357.8, 2539.9, 16.7)`, LV Airport `(1410.4, 1790.9, 10.8)`, LS Airport `(1434.4, -2453.4, 13.5)`, SF Airport `(-1164.0, -199.5, 14.1)`.
  - **7 Marine fuel zones** (`30.0 m` radius): Bayside `(-2192.2026, 2451.7988, 1.4503)`, SF North `(-1679.1454, 1476.4565, 1.2309)`, Easter Basin `(-1635.8868, 187.7887, 0.6777)`, Santa Maria `(192.7418, -1947.5878, 1.4659)`, Ocean Docks `(2702.3762, -2294.0823, 1.4937)`, Palomino `(2313.3, 514.686, 1.6188)`, LV North `(258.6, 2959.2, 1.0)`.
  - **18 Ground gas station map markers:** Idlewood, Emerald Isle, Bone County, Juniper Hollow, Angel Pine, El Quebrados, Flint County, Easter Basin, Dillimore, Whetstone, Tierra Robada South, Redsands West, Spinybed, Strip East, Come-A-Lot, Montgomery, Temple/Mulholland, Tierra Robada North.
  - **Gradual fill rate:** `+2` fuel per frame (at 30 FPS = `60` units/s) up to `1000`, charging `$20` per second (`1000 ms`).
- **Fuel canister:** Bought on foot at any pump for `$150`; held in player inventory (boolean); while stopped in a land/boat vehicle, holding the trigger keys for `2000 ms` fills fuel to `1000` and consumes the canister.

### Verified GTA SA 1.0 US addresses and offsets

Checked against the managed `gta_sa.exe` (1.0 US, 14,383,616 bytes):

| Symbol / Field | Address / Offset | Verification & port note |
|---|---|---|
| `CVehicle::m_pHandlingData` | `CVehicle + 0x384` | 38 references in `CVehicle` (`0x6D0000..0x6E5000`). |
| `tHandlingData::m_transmissionData.m_nEngineType` | `handling + 0x75` (`0x2C + 0x49`) | Matches `handling.cfg` `'E'` (`0x45` = 69) on `BAGGAGE`, `FORKLIFT`, `RCBANDIT`, `RCTIGER`, `RCCAM`. |
| `CVehicle::m_nVehicleFlags` (`bEngineOn`) | `CVehicle + 0x428` bit 4 (`0x10`) | Already verified in `Game.h` (`CVehicle::EngineOn()` / `SetEngineOn()`) and `CHeli::ProcessControl` (`0x6C7050`). |
| `CHeli::m_fHeliRotorSpeed` | `CVehicle + 0x84C` | 18 references in `CHeli` (`0x6C4EC5..0x6C6822`). |
| `CWorld::FindObjectsInRange` | `0x564A20` | Already verified and used in `ScenePartner.cpp`; preferred over `0x5693F0` to scan static buildings cleanly. |
| `CObject::m_nObjectFlags` | `CObject + 0x140` | Verified in `Objects.cpp`; combined with `IsVisible() && (Flags() & 1)` and opcode `0x0366` for undamaged check. |
| `CRadar::DrawBlips` | `0x588050` | Already hooked by `Waypoint.cpp`; exposed via callback to avoid MinHook collision and save pollution. |

## 2. Predicted co-op failure modes & mitigations

Drawing from SA:COOP's entity replication, vehicle ownership, mission, and test-harness history:

| # | Predicted failure mode | Root cause in original / co-op | Mitigation in native co-op design |
|---|---|---|---|
| 1 | **Pool memory corruption & slot reuse** | Original stores fuel in `CVehicle + 0x8/+0x9` (`CPlaceable::m_placement`). Reused pool slots inherit stale fuel; `m_placement` can corrupt entities without matrices. | Store fuel externally in C++ keyed by `(worldGen, netId)` and `(worldGen, handle)`. Revalidate handle generation + pointer + model every tick. |
| 2 | **Owner/mirror engine tug-of-war** | `Vehicles::ApplyMirror` overwrites `EngineOn` from `VehicleState::F_ENGINE` every frame. Mirror-side cutoff fights the owner and stutters audio. | Only the vehicle's **owner** simulates fuel consumption and mutates `EngineOn` / `fRotorSpeed`. Mirrors display synced fuel passively. |
| 3 | **Seat-swap infinite fuel exploit** | Guest takes driver seat (`G_VEH_OWNER` -> `TakeOwnership`) of a nearly-empty car and rolls a brand-new random `[400..1000]` tank. | Broadcast `GASF` fuel state on init, every 50-unit delta (or 2s), refuel, stall, and peer join/resync. Retain a 60s `netId` grace cache across temporary unstreaming. |
| 4 | **Guest fuel drain during host story missions** | Story scripts only run on the host; local `$ONMISSION` is `0` on guests (`coop-architecture.md` §6). | Read `frame.mission` and `frame.scene` from `coop.asi` (aggregates `RunningMission`, `HostMissionRecent`, `HostReplicating`, `HostCutsceneHere`, `SideLeading`). |
| 5 | **High-FPS / Framerate Vigilante 2x–4x burn rate** | Original adds speed/throttle/oil-leak penalties once per `wait 0` frame. 60/120 FPS burns fuel 2x–4x too fast. | Normalize all per-frame fuel penalties and refuel increments to 30 Hz (`dtSeconds * 30.0f`). |
| 6 | **Alt+Tab / pause / load spike empties tank** | Unclamped `dt` across pause, Alt+Tab, or save loading drains entire tank or charges excessive refuel cash in one tick. | Clamp `dt <= 0.25s`; suspend simulation during `paused`, `menu`, `saving`, `restarting`, `scene`, and reset state on `world` generation change. |
| 7 | **Helicopter mirror keeps roaring while falling** | Original only lowers `CHeli + 0x84C`, leaving `EngineOn` true; `VehicleState` syncs `F_ENGINE`, not `0x84C`. | On heli cutoff, both cap `fRotorSpeed <= 0.03f` and set `EngineOn = false` so mirrors receive `F_ENGINE = 0`. |
| 8 | **Stalled engine stays dead after gas can / refuel** | Original auto-restart only triggers when `100 < fuel < 200` and only for subclasses `0` and `4`; gas can jumps directly to `1000` (and bikes/boats/helis never restart when cutscene is off). | Track `stalledByFuel` per vehicle. Restart engine automatically for all subclasses whenever fuel rises `>= Gas_empty` on a fuel-stalled vehicle; never override externally stopped engines. |
| 9 | **Negative cash during refueling & guest money sync** | Original checks `money > 1` then subtracts `$20`, letting cash go negative. | Charge only when `money >= cost` (or proportional per-tick cost capped at available funds) via `CPlayerInfo::money` so `Progress.cpp` persists guest spending accurately. |
| 10 | **Cutscene phantom sky-car & camera lockout** | `GasStation.qa` spawns a temporary car at `z+10`, warps CJ in/out, deletes it, freezes controls, and locks camera for 10s — breaks `Vehicles` sync and passenger attachment. | Use seamless in-world live refueling (progressive fill + audio + HUD indicator) with zero fake vehicle spawns and zero camera lockouts. |
| 11 | **Radar blip save pollution & `0x588050` hook conflict** | 18+ script blips consume `CRadar::ms_RadarTrace[175]` slots and save into `GTASAsf*.b` / `partner_world.b`; hooking `CRadar::DrawBlips` directly conflicts with `Waypoint.cpp`. | Render gas station blips via a registered overlay callback inside `Waypoint.cpp`'s `HookDrawBlips`. Zero trace slots used, zero save contamination. |
| 12 | **Hot-reload crash / dangling callbacks** | Unloading `Gasoline.asi` via `DevHotReload` while packet callbacks, radar callbacks, or `waveOut` audio threads remain registered crashes GTA. | Cleanly unregister mod packet & radar callbacks and stop the `waveOut` audio thread in `HotReloadShutdown()` and `DLL_PROCESS_DETACH`. |
| 13 | **RC toys & interiors** | RC toys (`CPlayerInfo::remoteVehicle`) keep player on foot; interiors/mod shops lock controls. | Require `playerArea == 0`, exclude RC models (`441, 464, 465, 501, 564, 594`), wrecked vehicles, BMX, trains, and trailers. |
| 14 | **Asymmetric mod installation** | One player enables Gasoline Mod while another disables it. | `G_MOD_DATA` tag `GASF` is ignored by peers without the mod. Local player never fights a non-mod peer's vehicle ownership. |
| 15 | **Key conflict when buying canister at pump** | Original uses Enter/Exit Vehicle (`F`), which accidentally enters parked cars next to the pump. | Default canister buy/use key to dedicated configurable virtual key (`E` = `0x45` by default) with clear on-screen prompt. |

## 3. Architecture & protocol

### Client API (`CoopGetVehicleFuelApiV1`)

Header: `src/client/shared/api/VehicleFuelApi.h`, implementation: `src/client/entities/vehicle/VehicleFuelBridge.cpp`.
Follows `AmbientPedApi.h`: plain C structs, size/version validated, game-thread only, zero borrowed pointers.

- `frame(FuelFrame*)`: world generation, clocks, session/host/mission/scene/menu/HUD flags, screen size, local player state & money.
- `playerVehicle(VehicleInfo*)`: local player's current vehicle (driver or passenger), ownership, subclass, electric flag, engine/speed/pedals/health/rotor.
- `resolveHandle(handle, VehicleInfo*)` / `resolveNetId(netId, VehicleInfo*)` / `nearestVehicle(pos, radius, VehicleInfo*)`.
- `nearPump(pos, radius, Position* outPump)`: scans static `3465` buildings via `0x564A20` and undamaged dynamic `1686/1676/3465/1244` objects in `ObjectPool`.
- `setEngine(world, handle, on, rotorCap)`: owner-only validated mutation.
- `chargeMoney(world, delta)`: safe non-negative money adjustment.
- `worldToScreen(pos, sx, sy, depth)`: wraps `game::WorldToScreen`.
- `setRadarCallback(cb)` / `drawRadarBlip(...)`: clean overlay through `Waypoint.cpp`'s `HookDrawBlips`.

### Co-op sync protocol (`GASF`)

Uses `CoopSendModPacket` / `CoopSetModPacketCallback` with `G_MOD_DATA`, tag `GASF` (`0x46534147` little-endian), channel `0` (`CH_RELIABLE`).

- **Packet `FUEL_STATE` (kind = 1, 14 bytes):**
  `u8 version=1, u8 kind=1, u16 netId, u16 fuel (0..1000), u8 flags (bit0=stalled, bit1=refueling), u8 ownerId, u32 seq, u16 reserved`
  Sent by the vehicle's owner on init, every >= 50-unit change (throttled >= 1.5s), refuel start/completion, stall, and in response to `FUEL_QUERY`. Mirrors validate `sender == vehicle.owner` (or cache for unstreamed/pending `netId`) and apply monotonically per `(owner, seq)`.
- **Packet `FUEL_REQUEST_REFUEL` (kind = 2, 10 bytes):**
  `u8 version=1, u8 kind=2, u16 netId, u16 addFuel (0..1000), u32 seq`
  Sent when an on-foot player consumes a canister next to a partner-owned stopped vehicle. The vehicle owner validates ownership, stopped state, and deduplicates `(sender, seq)`, then refills the tank, restarts a fuel-stalled engine, and broadcasts `FUEL_STATE`.
- **Packet `FUEL_QUERY` (kind = 3, 6 bytes):**
  `u8 version=1, u8 kind=3, u32 seq`
  Sent once after joining/resyncing so owners re-broadcast active vehicle fuel levels.

### Plugin layout (`modpack/mods/gasoline/`)

- `mod.json`: `id: "gasoline"`, `target: "gasoline"`, `out: "Gasoline.asi"`, `category: "gameplay"`, `defaultEnabled: false`, `release: true`, `hotReload: true`.
- `Gasoline.ini`: configurable fuel rate, mission toggle, audio volumes, oil-leak toggle, per-subclass toggles, HUD layout/style/colors/blips, canister price/hold/keys.
- `config.h/.cpp`, `stations.h/.cpp`, `coop_sync.h/.cpp`, `fuel_sim.h/.cpp`, `hud.h/.cpp`, `sound.h/.cpp`, `dllmain.cpp`.

## 4. Test scenarios

### A. Offline native C++ suite (`modpack/tests/test_gasoline.cpp`)

```powershell
python tools/test.py --native gasoline
python tools/test.py --native gasoline/station-price-and-restart
python -m unittest modpack.tests.test_gasoline_evidence
```

The first command runs the complete [C++ executable](../modpack/tests/test_gasoline.cpp) against a fake world. It covers configuration, vehicle selection and persistence, burn rates, engine control, refueling, co-op handoff, packet handling, world changes, blips and audio. The station case checks every 100 ms through a complete fill with enough cash to distinguish `$20` from `$200`, plus a billable 250 ms final fraction. The canister case checks interruption, consumption and the one-tick sound pulse. World reset reuses the same IDs with a deterministic garage spawn.

The second command isolates the pricing and restart regression. Use `--list-native` for all case names. The last command tests the [evidence verifier](../tools/gameplay_tests/gasoline.py) with incomplete, contradictory and misidentified traces. Run `python tools/test.py --properties gasoline` for generated frame sequences and `python tools/test.py --mutations gasoline` to verify that the checks catch four deliberate regressions.

### B. Live isolated GTA SA scenarios (`tools/gameplay_tests/probe/cases/gasoline/`)

```powershell
python tools/test.py gasoline/canister-buy-and-refuel --game --keep-open
python tools/test.py gasoline/fuel-drain-and-stall --game --keep-open
python tools/test.py gasoline/station-refuel --game --keep-open
python tools/test.py --close
```

The [fixture](../tools/gameplay_tests/probe/GasolineFixture.cpp) spawns an Admiral (`445`), seeds fuel once and supplies canister inputs where needed. Fuel, inventory and stall status are plugin reports. The probe reads the driver, vehicle, engine flag and player balance from GTA. The runner compares both sources with `Gasoline.log` and the default rules:

- **Drain:** idle on Grove Street, `57 → 56 → 55 → 54` at 2 s per unit. The engine stays on at 55 and shuts off at 54.
- **Station:** stopped beside a streamed Idlewood pump, `30 → 1000` at 60 units/s. Restart on the first sample at or above 55. Debit `$20` each second, plus a rounded proportional charge if the final fraction reaches 250 ms.
- **Canister:** pay `$150` on foot, gain one canister, enter a stalled car away from the pump and hold use while stopped. Fuel stays at 30 until 2 s, then reaches 1000, inventory clears and the engine restarts.

`tick_ms` comes from the fuel frame. Count the seed tick using the preceding frame and cap each delta at 250 ms. Engine and money callbacks precede the coherent `fuel state` sample for that tick. Use `summary.json` for the final verdict; `result.json` contains only the in-game probe's verdict.

### C. Offline replay

Use `python tools/test.py --replay build/test-runs/RUN_ID` on a live run or pass its `fuel.gfl` directly. The [solo replay adapter](gameplay-test-architecture.md#gasoline) runs the current `FuelSim` against recorded inputs. The saved station capture came from the faulty `$200/s` ASI. Reproduce the issue without launching GTA:

```powershell
# Generate and verify the isolated comparison source.
python tools/test.py --mutations gasoline/station-price
$variant = "build/gameplay-tests/mutant_gasoline_station-price/source/fuel_sim.cpp"
# Expected FAIL (exit 1) at tick 27. Choose a new output filename each time.
python tools/test.py --replay modpack/tests/station-price.gfl --replay-source $variant --shrink build/reduced.gfl
python tools/test.py --replay build/reduced.gfl --replay-source $variant
# Expected PASS with the current source: $20 on the prefix, $320 for the full tank.
python tools/test.py --replay build/reduced.gfl
python tools/test.py --replay modpack/tests/station-price.gfl
```

## 5. Live 1.0 US validation & discoveries

Validated on classic GTA San Andreas 1.0 US (`gta_sa.exe` `14,383,616` bytes) via `tools/test.py --game --keep-open`:

- **Real engine discovery during live testing:** Untouched gas pumps placed by binary IPLs (`lae_stream1.ipl`, model `1676` at Idlewood) exist as `CDummy` (`ENTITY_TYPE_DUMMY = 5`) entities until disturbed into `CObject`s. Updating `FindNearPump` in `VehicleFuelBridge.cpp` to query `CWorld::FindObjectsInRange` (`0x564A20`) across buildings, objects, and dummies fixed detection of untouched map pumps.
- **Real co-op discovery during unit testing:** Packets arriving via `Receive()` before the first `Tick()` were cleared by initial `ResetWorld()`. Preserving the inbox on the `world == 0 -> firstWorld` transition fixed first-tick sync delivery.

| Suite / Scenario | Result | Notes |
|---|---|---|
| `test_gasoline` | PASS | Includes owner/mirror/handoff, partner canister assist, FPS independence, heli rotor cap, packet security |
| `$200/s` comparison build | Expected FAIL | Native balance assertion failed at 1 s. Live `station-price` rejected the first `$200` debit even though the probe reported PASS and the tank reached 1000. Reloading the original plugin restored the `$320` total. |
| `gasoline/canister-buy-and-refuel` (live, gen 1) | PASS (2.44 s scenario, 47 ms reset) | Bought canister at live Idlewood pump (`-$150`), refueled stalled car to `1000`, restarted engine |
| `gasoline/fuel-drain-and-stall` (live warm, gen 2) | PASS (6.23 s scenario, 47 ms reset) | Drained low fuel across `55`, verified native `CVehicle::EngineOn()` turned off |
| `gasoline/station-refuel` (live warm, gen 3) | PASS (16.56 s scenario, 47 ms reset) | Refueled stalled car at Idlewood pump `30 -> 1000`, restarted engine, charged cash |
| `fair-police/bike-response` (live regression) | PASS (8.33 s scenario, 47 ms reset) | Confirmed shared probe/fixture extensions caused zero regression |
