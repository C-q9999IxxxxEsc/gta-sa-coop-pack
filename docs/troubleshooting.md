# Troubleshooting gameplay bugs

1. Reproduce solo first, then with a peer. Check `instance/coop/coop.log` and identify which client simulates the affected entity. Mirrors follow the owner's updates.
2. Compare live state before, during and after the trigger. Use `src/client/shared/game/Game.h` for field offsets and `tools/re/` to trace native GTA 1.0 US writes. For stuck traffic, check cruise speed (`CVehicle + 0x3D0`) separately from actual speed and physics status.
3. Close GTA and the co-op server. From the repo root, build and deploy to the existing test instance (replace `<version>`):

   ```powershell
   python tools/dev.py deploy --target client --game "dist\GTA-SA-Coop-Pack-<version>\instance"
   ```

4. Run `instance\Play-Modpack.cmd` directly and repeat the repro. `Play-Coop.cmd` can rebuild the instance from an older payload. If unsure, compare `instance\coop.asi` with `build\release\bin\coop.dll` by SHA-256.
