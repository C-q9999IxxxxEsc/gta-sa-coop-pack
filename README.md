# GTA SA Co-op Pack

A multiplayer modpack for **classic GTA San Andreas (Windows)**, built on [SA:COOP](https://github.com/Karimov-Akbar/sa-coop).

## Requirements

- A working Windows installation of **GTA San Andreas 1.0 US** (`gta_sa.exe`, `14,383,616` bytes, SHA-256 `a559aa772fd136379155efa71f00c47aad34bbfeae6196b0fe1047d0645cbd26`).
- The game itself is not included. Unmodified Steam/Rockstar Launcher builds, other versions, and Definitive Edition are rejected before installation—Setup does not downgrade or replace `gta_sa.exe`.
- A writable folder outside `Program Files` (such as `C:\Games\GTA San Andreas`) is recommended. Every player should install the same release version.

## Quick Start (Launcher — Recommended)

1. Download `GTA-SA-Coop-Pack-<version>.zip` from **Releases** (not GitHub's "Source code" ZIP) and extract it anywhere **outside** your GTA folder (e.g. `C:\Games\GTA-SA-Coop-Pack`).
2. Double-click **`Play-Coop.cmd`** to open the GUI Launcher:
   - Select your GTA San Andreas 1.0 US folder once (read-only — your original game folder is never modified, and leftover mods in it are completely ignored).
   - Toggle which pack mods you want enabled, or click **Open local-mods** to layer private/third-party mods on top.
   - Click **Play GTA SA** (creates a zero-extra-GB linked `instance/` folder and caches it for instant relaunches).
3. Press **F9** in-game to host or join a co-op session.

*(Prefer installing directly into your GTA folder instead? Run **`Setup.cmd`** and launch via `Play-Modpack.cmd`, or remove via **`Uninstall.cmd`**. See [modpack/PLAYER-README.md](modpack/PLAYER-README.md) for details.)*

## Configure Mods, Update & Uninstall

1. **Toggle optional mods or update in place:** Close GTA San Andreas and re-run **`Setup.cmd`** against the same game folder. Unchecked optional mods are removed cleanly and newer releases update in place while preserving your configs and original backups.
2. **Full uninstall:** Close GTA San Andreas and double-click **`Uninstall.cmd`** from the extracted release folder, then select the same GTA San Andreas folder.
   - Removes files added by the pack and restores the original backed-up files.
   - Any pack files you modified after installation are preserved under `<game>\.gta-sa-coop-pack\transactions\<id>\modified\`.
   - Saves, server progress, and player profiles are not touched.

## Included

- **Modified SA:COOP 0.3.5** (protocol 67): menu mouse input and occupied-seat car-entry fixes, borderless window defaults with automatic monitor resolution.
- **Core fixes & limits**: SilentPatch, Widescreen Fix, Framerate Vigilante (60 FPS, keep GTA's frame limiter on), Mod Loader, `DirectoryLimits.asi` (lightweight Clothes & Cutscene directory limit adjuster).
- **Content & gameplay mods**: Authentic Clothing Pack V2 with `ShoppingDatLimitAdjuster` compatibility loader, `PedRobbery.asi` (aim at pedestrians for `[R]` Rob/Threaten, `[Y]` Greet, `[N]` Antagonize, `[X]` Defuse), and `Pigeons.asi` (feed city pigeons, befriend allies, or provoke a hostile flock).

## Building from Source

Requires Windows, Git, Python 3.11+, and the project's LLVM-MinGW toolchain:

```powershell
powershell -ExecutionPolicy Bypass -File tools/get-toolchain.ps1
python tools/build.py
python -m unittest discover -s modpack/tests -v
python tools/modpack.py build --dependencies path\to\modpack-dependencies.zip
```

For fast local iteration directly from git (incremental compile + sync of chosen mods without building ZIPs):

```powershell
python tools/modpack.py mods
python tools/modpack.py sync --game "C:\Games\GTA San Andreas" --disable clothing
python tools/modpack.py new-mod my-mod --with-ini
python tools/modpack.py add-mod path\to\DownloadedMod.zip --id my-third-party-mod
```

See [modpack/README.md](modpack/README.md) for maintainer and release instructions.

## License & Credits

The SA:COOP source license is preserved in [LICENSE](LICENSE). Third-party mods and assets retain their respective licenses and credits—see [modpack/CREDITS.md](modpack/CREDITS.md).
