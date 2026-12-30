# Troubleshooting gameplay bugs

For repeatable free-roam scenarios and faster reruns, see the [gameplay testing roadmap](gameplay-testing-roadmap.md).

1. Reproduce solo first, then with a peer. Check `instance/coop/coop.log` and identify which client simulates the affected entity. Mirrors follow the owner's updates.
2. Compare live state before, during and after the trigger. Use `src/client/shared/game/Game.h` for field offsets and `tools/re/` to trace native GTA 1.0 US writes. For stuck traffic, check cruise speed (`CVehicle + 0x3D0`) separately from actual speed and physics status.
3. Add a temporary log at the decision point. Include the entity ID and the values that determine whether the fix runs.
4. Close GTA and the co-op server. From the repo root, build and deploy to the existing test instance (replace `<version>`):

   ```powershell
   python tools/dev.py deploy --target client --game "dist\GTA-SA-Coop-Pack-<version>\instance"
   ```

5. Run `instance\Play-Modpack.cmd` directly, repeat the repro, and confirm in `coop.log` that the fix ran for the intended entity. `Play-Coop.cmd` can rebuild the instance from an older payload. If unsure, compare `instance\coop.asi` with `build\release\bin\coop.dll` by SHA-256.
6. Test relevant exceptions: police, mission vehicles, scripted NPCs, and multiplayer mirrors. Check that the fix skips them when appropriate, then remove temporary logging.

## Aiming from a car works but left-click doesn't fire (1.0 US)

GTA stores separate fire bindings for driving and walking. In co-op, try a loaded SMG in a regular car. While aiming out the window, press the key listed for **Fire** under **Options → Controller Setup → Redefine Controls → Vehicle Controls** (normally **Right Ctrl**). If that fires, bind left-click to **Fire**, not **Secondary Fire**. There's no need to reset other controls or delete `gta_sa.set`.

If the key also fails, check `CPad::NewState.ButtonCircle` and `bDisablePlayerFireWeapon`. The driving input mapper (`0x52F7B0`) writes **Fire** to `ButtonCircle` (`+0x22`) and **Mouse Look** to `m_bVehicleMouseLook` (`+0x2C`). The lean-out task calls `CPad::GetWeapon` at `0x62D881` to choose between aiming and firing. If the player never leans out, check **Mouse Look**, the active weapon and ammo first.

## Device Selection appears only in a local build

Check whether `SilentPatchSA.asi` is installed in the instance root. On a multi-monitor setup, the stock game can show **Device Selection** even in borderless mode. The release includes SilentPatch by default. For the same launcher and mod selection, run `python tools/modpack.py build --local`, open `dist\local\Play-Coop.cmd` and keep SilentPatch enabled. For a minimal test instance, add `--enable silentpatch` when creating it. The automated gameplay host accepts this dialog, so verify a normal launch too.

## Loading-screen crash in a deeply nested instance (1.0 US)

If `crash.log` reports a write to `00000024` with `00823FD0` and `00538966`, `005389A4` or `005389C4` on the stack, check the instance path. GTA can pass a failed file open to its read, seek or line-reading code. A gameplay probe may pass because its temporary directory is shorter.

`CFileMgr::Initialise` (`0x5386F0`) records the working directory. `SetDir` (`0x5387D0`) builds paths in a 128-byte buffer at `0xB71A60`, immediately before the stored root at `0xB71AE0`. The startup suffix `\data\decision\allowed\` and terminating NUL leave 104 bytes for the working directory in the Windows ANSI code page.

The pack's `vorbisFile.dll` uses the Windows short path for both the working directory and ASI loading when needed. Mixing long and short names can trigger a false duplicate `modloader` warning. If no short name fits, move the pack closer to the drive root. Verify with `instance\Play-Modpack.cmd` from the actual install path and check that the menu responds.

## No way out of a house and no yellow entrance marker (1.0 US)

Search `coop.log` for `In interior` and `has no way out`. `OpenLockedHouse` in `src/client/features/entrances/Entrances.cpp` repairs an interior with no way out. The decision is in `WayOut.cpp` and follows the game's own rules:

- **Links:** `CEntryExitManager::LinkEntryExit` (`0x43F050`) links an entrance with `CREATE_LINKED_PAIR` (flag `0x4`) to the first one of its name without it. That one links back if it has no link. A house's door has the flag; its way out doesn't.
- **Walking in:** a linked entrance takes the player to its link's exit position and area. An unlinked one takes the player to its own exit position and area. So `m_nArea` is where a linked entrance stands, but where an unlinked one leads.
- **Markers:** `CEntryExitManager::Update` (`0x440E12`) draws the marker on an open entrance that is linked and stands in the current area, or unlinked and leads out of it.

An open entrance near the player that has its marker and leads to area 0 is a way out, and then nothing is changed. Otherwise a shut way out is opened. An unlinked way out without the flag gets the one door of its name that has it, as the game would link it.

The Verdant Meadows house (`DESHOUS`, interior 10, near 420,2536) is the only house where both entrances carry the flag, so the game never links them. Entrance 186 stands in the room and leads outside; 190 stands at the door upstairs and leads in. Upstream 0.3.6.1 took it for a broken house and linked the two (`... opened again`), which removed the marker and the exit. A house whose inside exit has no link and no door, for example Sweet's or Ryder's house teleported into in a save without their story doors, has no marker and loops back inside in a plain game too.

Check the decision offline with `python tools/test.py --native entrances` and `python tools/test.py --mutations entrances`. In the game, `python tools/test.py entrances/verdant-meadows-house --game` covers the bought and unbought house. `python tools/test.py entrances/house-survey --game` puts CJ in ten houses without the door and walks him out. Its details list each house's link, flags, marker and result.

## NPCs standing still after a scripted task (1.0 US)

A scripted task can **replace** the task in its slot. GTA deletes the old task and does not restore it when the script finishes. Check all five primary slots on the owning client before assignment, during the response and after it ends. `ActivePrimaryTaskType` reports only the first occupied slot.

For example, [Fair Police](fair-police.md) exposed this sequence:

| Officer state | Slot 3 (primary) | Slot 4 (default) |
|---|---|---|
| Patrolling | Wander (`912`) or police behavior (`1104`) | Stand still (`203`) |
| Responding to `05E2` | Combat intervention (`1000`) | Stand still (`203`) |
| Response ended, officer stuck | Empty | Stand still (`203`) |

Slots 0–2 take priority. A temporary task such as stepping around a pedestrian (`917`) can hide the missing patrol until it ends. Check that the officer keeps walking after that task finishes.

In [AmbientPeds.cpp](../src/client/entities/ped/AmbientPeds.cpp), `CanResumePatrol` and `Retire` check that the intervention displaced a patrol, the same default remains and slot 3 is empty or still holds the exact intervention. The owner creates a fresh patrol with `GetWanderTaskByPedType` (`0x673D00`) and installs it with `CTaskManager::SetTask` (`0x681AF0`). This preserves higher-priority responses and avoids clearing unrelated tasks with `0792`.

### When the NPC starts in a vehicle

Check the first **subtask** before adding a separate exit command. In [Fair Police](fair-police.md#dispatch-algorithm), `05E2` says “on foot” but starts with leave-car (`704`) for a seated officer, including a bike rider. The owning client showed this sequence:

| Officer state | Slot 3 | Slot 4 |
|---|---|---|
| Driving or riding | Drive-wander (`711`) | Simple drive (`709`) |
| Getting out | Intervention (`1000`) with child `704` | Simple drive (`709`) |
| On foot | Same intervention (`1000`) | Wander (`912`) |
| Response ended | Empty | Wander (`912`) |

An empty slot 3 is healthy here: GTA already supplied a walking patrol in slot 4. Check seat stability when **starting** a task. Once assigned, follow the exact root task and target through the exit. If GTA refuses an abort mid-animation, recheck ownership and task identity before cancelling after the exit.

If `704` stays active while distance to the target grows, log the seat and actual vehicle speed. In testing, a passenger waited for the car to slow down while the driver kept going. Fair Police selects the driver of a moving patrol and allows passengers when stopped.

## Alt+Tab and background audio (1.0 US)

Trace both the per-frame focus checks and the window messages. Searching only for callers of `IsForegroundApp` (`0x746060`) misses the audio pause in `MainWndProc`. Look for writes to `ForegroundApp` (`0x8D621C`) and inspect the surrounding branches.

- `CAEStreamThread::MainLoop` checks focus at `0x4F15E1`. The check at `0x4D9875` in `CAEAudioHardware::Service` discards its result.
- `MainWndProc` calls `PauseAllSounds` (`0x507430`) at `0x747FA5` and `ResumeAllSounds` (`0x507440`) at `0x747FE4`. With `run_in_background = 1`, check the **loaded process** for five NOPs at each site. A stock executable on disk still has both calls.
- The stock music buffer flags at `0x4F2367` (`0x182A8`) already include `DSBCAPS_GLOBALFOCUS`. If audio stops only on return, check the separate `WM_SETFOCUS` menu request at `0x748063` in `src/client/shared/ui/input/Input.cpp`.

Test a playing station through focus loss and return. Check whether the track advances while away and whether the pause menu opens on return. Compare solo and co-op: the focus menu hook is session-dependent.

## World prop scans and ground raycasts (1.0 US)

Interactive map props placed by binary IPLs in `gta3.img` (such as gas pumps `1676` at Idlewood in `lae_stream1.ipl`) stream in as `CDummy` (`ENTITY_TYPE_DUMMY = 5`), not `CObject`. GTA converts them into `ObjectPool` entries only after something disturbs or collides with them.

- Scanning only `ObjectPool` or calling `CWorld::FindObjectsInRange` (`0x564A20`) with `dummies = false` misses untouched props. Pass `buildings`, `objects` and `dummies` as needed, with a buffer large enough for dense city blocks (256+ entries; 64 saturates in Los Santos), and run `HAS_OBJECT_BEEN_DAMAGED` (`0x0366`) only on validated `CObject` handles.
- Under canopies, overhangs or bridges, `FindGroundZFor3DCoord` (`0x5696C0`) started at `z + 3.5f` (such as `Fixtures::Ground`) hits the roof instead of the pavement. Cast from `z + 1.0f` when placing vehicles or peds under structures (see `GroundUnderCanopy` in [GasolineFixture.cpp](../tools/gameplay_tests/probe/GasolineFixture.cpp)).

## Vehicle state and custom mod sync (1.0 US)

- CLEO scripts often store custom per-vehicle fields in `CVehicle + 0x8/+0x9` (`CPlaceable::m_placement`). In co-op, keep mod state in external maps keyed by `(worldGen, netId)` or validated local handle so reused pool slots never inherit stale values.
- `Vehicles::ApplyMirror` overwrites `CVehicle::EngineOn` (`+0x428` bit 4) from `VehicleState::F_ENGINE` every frame and does not replicate `CHeli::m_fHeliRotorSpeed` (`+0x84C`). Mutate engine state on the owner only; for helicopter cutoffs, clear `EngineOn` as well as capping `+0x84C` so mirrors stay consistent.
- `G_MOD_DATA` packets can arrive via callback before a plugin's first game tick observes the initial `world` generation (`0 -> N`). Clear queued packets only when switching between live worlds (`prevWorld != 0`), not on initial bind.
- Never call `waveOutOpen`, spawn `std::thread`, or load extra DLLs inside `DllMain(DLL_PROCESS_ATTACH)` (Windows loader lock deadlock). `tools/test.py --keep-open` loads plugins via `DevHotReload.asi` outside `DllMain` and can hide standalone loader-lock bugs; always verify at least one **cold** `--game` run without `--keep-open`.
- `CRadar::TransformRadarPointToScreenSpace` (`0x583480`) returns `640x448` coordinates when `FrontEndMenuManager.m_bDrawingMap` (`0xBA6748 + 0x59`) is set, and back-buffer pixels on the HUD radar. Passing its output straight to `CSprite2d::DrawRect` clusters map blips in the top-left corner and makes them drift while panning; draw custom map/radar blips through `CRadar::DrawRadarSprite` (`0x585FF0`) instead.
