# Troubleshooting gameplay bugs

1. Reproduce solo first, then with a peer. Check `instance/coop/coop.log` and identify which client simulates the affected entity. Mirrors follow the owner's updates.
2. Compare live state before, during and after the trigger. Use `src/client/shared/game/Game.h` for field offsets and `tools/re/` to trace native GTA 1.0 US writes. For stuck traffic, check cruise speed (`CVehicle + 0x3D0`) separately from actual speed and physics status.
3. Add a temporary log at the decision point. Include the entity ID and the values that determine whether the fix runs.
4. Close GTA and the co-op server. From the repo root, build and deploy to the existing test instance (replace `<version>`):

   ```powershell
   python tools/dev.py deploy --target client --game "dist\GTA-SA-Coop-Pack-<version>\instance"
   ```

5. Run `instance\Play-Modpack.cmd` directly, repeat the repro, and confirm in `coop.log` that the fix ran for the intended entity. `Play-Coop.cmd` can rebuild the instance from an older payload. If unsure, compare `instance\coop.asi` with `build\release\bin\coop.dll` by SHA-256.
6. Test relevant exceptions: police, mission vehicles, scripted NPCs, and multiplayer mirrors. Check that the fix skips them when appropriate, then remove temporary logging.

## Alt+Tab and background audio (1.0 US)

Trace both the per-frame focus checks and the window messages. Searching only for callers of `IsForegroundApp` (`0x746060`) misses the audio pause in `MainWndProc`. Look for writes to `ForegroundApp` (`0x8D621C`) and inspect the surrounding branches.

- `CAEStreamThread::MainLoop` checks focus at `0x4F15E1`. The check at `0x4D9875` in `CAEAudioHardware::Service` discards its result.
- `MainWndProc` calls `PauseAllSounds` (`0x507430`) at `0x747FA5` and `ResumeAllSounds` (`0x507440`) at `0x747FE4`. With `run_in_background = 1`, check the **loaded process** for five NOPs at each site. A stock executable on disk still has both calls.
- The stock music buffer flags at `0x4F2367` (`0x182A8`) already include `DSBCAPS_GLOBALFOCUS`. If audio stops only on return, check the separate `WM_SETFOCUS` menu request at `0x748063` in `src/client/shared/ui/input/Input.cpp`.

Test a playing station through focus loss and return. Check whether the track advances while away and whether the pause menu opens on return. Compare solo and co-op: the focus menu hook is session-dependent.
