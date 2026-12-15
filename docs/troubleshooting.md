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
