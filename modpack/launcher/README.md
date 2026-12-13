# GTA SA Co-op Pack Launcher

Portable GUI launcher for **GTA SA Co-op Pack** that runs the game inside a clean, isolated instance without modifying your original GTA San Andreas folder.

## Files

- `Play-Coop.cmd` — double-click launcher (opens the GUI with no console window).
- `Updater.ps1` — checks stable `pack-vX.Y.Z` GitHub releases for a cumulative update and checksum. The small ZIP works without the optional assets. The launcher can import them from a local ZIP, extracted folder or the pinned v0.5.2 download. It verifies files before swapping, keeps lightweight installs lightweight and rolls back on failure. Only available in the packaged launcher for its own folder.
- `Launcher.ps1` — Windows Forms GUI for picking your modpack folder and base GTA SA folder, toggling pack mods (with dependency resolution), managing `local-mods/`, rebuilding, resetting, and launching GTA SA.
- `Instance.ps1` — engine that links vanilla base assets (0 extra GB), overlays pack + `local-mods/`, caches build fingerprints for instant relaunches, and safely unlinks junctions on rebuild/reset.
- `Reset-Instance.cmd` — standalone safe cleanup script.
- `../tests/test_launcher.py` — automated end-to-end verification tests.

## How it works

1. **Original GTA folder stays untouched:** `Instance.ps1` only *reads* from your GTA San Andreas 1.0 US folder.
2. **0 extra GB for base assets:** Heavy base asset folders (`anim`, `audio`, `data`, `models`, `movies`, `text`) are linked into `instance/` via Windows NTFS Directory Junctions (no admin required, works across drives). Small root binaries (`gta_sa.exe`, `eax.dll`, `ogg.dll`, `vorbis.dll`, and stock `vorbisHooked.dll`) are hardlinked on the same drive (or copied across drives).
3. **Immune to unclean GTA folders:** Leftover mods in your original GTA folder (`Pigeons.asi`, `CLEO.asi`, `dinput8.dll`, ENB, old `modloader/` packs, VirtualStore junk) are never linked into `instance/`. Even if your base folder already has Silent's ASI Loader, stock audio is recovered from `vorbisHooked.dll` automatically.
4. **Private / third-party mods (`local-mods/`):** Click **Open local-mods** in the launcher to drop unpublishable mods into `local-mods/scripts/` or `local-mods/modloader/<ModName>/`. They layer cleanly on top (`modloader/` subfolders use 0-byte junctions) and survive pack updates untouched.
5. **Fast relaunch:** If your base folder, pack manifest, selected mods, and `local-mods/` haven't changed, clicking **Play GTA SA** skips rebuilding and launches immediately.
6. **Safe reset:** Rebuilding or resetting unlinks all junctions first via `[IO.Directory]::Delete($path, $false)` so neither your original GTA folder nor `local-mods/` can ever be modified or deleted.

## Quick usage

Double-click `Play-Coop.cmd` (or pass `-PackDir` / `-BaseGame` explicitly):

```powershell
powershell -NoProfile -STA -ExecutionPolicy Bypass -File "C:\Users\user\git\sa-coop\modpack\launcher\Launcher.ps1" `
    -PackDir "C:\Users\user\Downloads\GTA-SA-Coop-Pack-0.3.0"
```
