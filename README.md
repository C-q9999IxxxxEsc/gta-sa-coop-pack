# GTA SA Co-op Pack

A multiplayer modpack for **classic GTA San Andreas (Windows)**, built on [SA:COOP](https://github.com/Karimov-Akbar/sa-coop).

## Requirements

- A working Windows installation of **GTA San Andreas 1.0 US** (`gta_sa.exe`, `14,383,616` bytes, SHA-256 `a559aa772fd136379155efa71f00c47aad34bbfeae6196b0fe1047d0645cbd26`).
- The game itself is not included. Unmodified Steam/Rockstar Launcher builds, other versions, and Definitive Edition are rejected before launch—the Launcher does not downgrade or replace `gta_sa.exe`.
- Your original GTA folder is **never modified** (even if it lives in `Program Files` or has old mods in it). Every player should run the same release version.

## Quick Start

1. Download the [v0.5.2 base pack (542 MiB)](https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack/releases/download/pack-v0.5.2/GTA-SA-Coop-Pack-0.5.2.zip) once. Extract it **outside** your GTA folder (e.g. `C:\Games\GTA-SA-Coop-Pack`). Already on v0.5.1 or v0.5.2? Start at step 2.
2. **Once only:** Close the launcher, GTA and the server. Right-click [Updater.ps1](https://raw.githubusercontent.com/C-q9999IxxxxEsc/gta-sa-coop-pack/pack-v0.5.3/modpack/launcher/Updater.ps1) → **Save link as** and replace `Updater.ps1` beside `Play-Coop.cmd`. Keep the `.ps1` extension.
3. Open **`Play-Coop.cmd`**, click **Update** and let the launcher restart. It downloads the latest cumulative update; you don't need to extract update ZIPs.
   - Select your GTA San Andreas 1.0 US folder once (read-only — your original game folder is never modified, and leftover mods in it are completely ignored).
   - Toggle which pack mods you want enabled, or click **Open local-mods** to layer private/third-party mods on top.
   - Click **Play GTA SA** (creates a zero-extra-GB linked `instance/` folder and caches it for instant relaunches).
4. Press **F9** in-game to host or join a co-op session.

See [modpack/PLAYER-README.md](modpack/PLAYER-README.md) for troubleshooting and extra CLI options.

## Configure Mods, Update & Reset

1. **Toggle optional mods or add private mods:** Open **`Play-Coop.cmd`**, check/uncheck pack mods (or drop private mods into `local-mods/`), and click **Play GTA SA**. Your edited `.ini` configs are preserved automatically.
2. **Update to a newer release:** Close GTA and the server, open **`Play-Coop.cmd`**, and click **Update to v…**. After restart, click **Play GTA SA**. If your launcher predates v0.5.3, follow [Quick Start](#quick-start) once.
3. **Remove / Reset:** Click **Reset Instance** in the Launcher (or run **`Reset-Instance.cmd`**) to safely unlink base folders and delete `instance/`, then delete the extracted pack folder. Your original GTA folder, saves, and `local-mods/` are never touched.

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
