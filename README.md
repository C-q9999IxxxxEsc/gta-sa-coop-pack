# GTA SA Co-op Pack

A multiplayer modpack for **classic GTA San Andreas (Windows)**, built on [SA:COOP](https://github.com/Karimov-Akbar/sa-coop).

[Co-op architecture diagrams](docs/coop-architecture.md) · [Gameplay tests and NPC behavior](docs/gameplay-test-architecture.md)

## Requirements

- A working Windows installation of **GTA San Andreas 1.0 US** (`gta_sa.exe`, `14,383,616` bytes, SHA-256 `a559aa772fd136379155efa71f00c47aad34bbfeae6196b0fe1047d0645cbd26`).
- The game itself is not included. Unmodified Steam/Rockstar Launcher builds, other versions, and Definitive Edition are rejected before launch—the Launcher does not downgrade or replace `gta_sa.exe`.
- Your original GTA folder is **never modified** (even if it lives in `Program Files` or has old mods in it). Every player should run the same release version.

## Quick Start

1. Download `GTA-SA-Coop-Update-<version>.zip` from the [latest release](https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack/releases/latest) (v0.5.4 or newer). Extract it **outside** your GTA folder (e.g. `C:\Games\GTA-SA-Coop-Pack`).
2. Open **`Play-Coop.cmd`** and select your GTA San Andreas 1.0 US folder.
3. Click **Play GTA SA**. The launcher creates an isolated `instance/` and caches it for future launches.
4. Press **F9** in-game to host or join a co-op session.

**Optional asset pack:** To add extra voices, skins, animations, clothing, Mod Loader and Framerate Vigilante, click **Use ZIP** for the [full v0.5.2 archive](https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack/releases/download/pack-v0.5.2/GTA-SA-Coop-Pack-0.5.2.zip), **Use folder** for an existing extracted pack, or **Download (542 MiB)**. The launcher verifies and imports the files once; the source can then be moved.

See [modpack/PLAYER-README.md](modpack/PLAYER-README.md) for troubleshooting and extra CLI options.

## Configure Mods, Update & Reset

1. **Toggle optional mods or add private mods:** Open **`Play-Coop.cmd`**, check/uncheck pack mods (or drop private mods into `local-mods/`), and click **Play GTA SA**. Your edited `.ini` configs are preserved automatically.
2. **Update to a newer release:** Close GTA and the server, open **`Play-Coop.cmd`**, and click **Update to v…**. After restart, click **Play GTA SA**. On v0.5.1 or v0.5.2 only, first close the launcher and replace [Updater.ps1](https://raw.githubusercontent.com/C-q9999IxxxxEsc/gta-sa-coop-pack/pack-v0.5.3/modpack/launcher/Updater.ps1) beside `Play-Coop.cmd` once.
3. **Remove / Reset:** Click **Reset Instance** in the Launcher (or run **`Reset-Instance.cmd`**) to safely unlink base folders and delete `instance/`, then delete the extracted pack folder. Your original GTA folder, saves, and `local-mods/` are never touched.

## Included

- **Modified SA:COOP 0.3.5** (protocol 67): menu mouse input and occupied-seat car-entry fixes, borderless window defaults with automatic monitor resolution.
- **Core fixes & limits**: SilentPatch, native `WidescreenFix.asi` (aspect ratio, Hor+ FOV, third-person aim alignment, unstretched HUD/radar, and resolution unlock), and `DirectoryLimits.asi` (lightweight Clothes & Cutscene directory limit adjuster).
- **Gameplay mods**: `PedRobbery.asi` (aim at pedestrians for `[R]` Rob/Threaten, `[Y]` Greet, `[N]` Antagonize, `[X]` Defuse), `SelfDriving.asi` (press `[I]` in the driver's seat to have the AI drive to your map waypoint; [spec](docs/self-driving.md)), `AskForRide.asi` (hitch a ride there from stopped NPC drivers; [spec](docs/ask-for-ride.md)), and `Pigeons.asi` (feed city pigeons, befriend allies, or provoke a hostile flock).
- **Fair Police** (optional, off by default): enable it in the launcher on both PCs for nearby officers to respond to NPC attacks in free roam. No CLEO required.
- **Gasoline Mod** (optional, off by default): co-op vehicle fuel consumption, engine stalling, ground/marine/airport refueling, portable fuel canisters, and radar markers ([spec](docs/gasoline-mod.md)). No CLEO required.

## Building from Source

Requires Windows, Git, Python 3.11+, LLVM-MinGW and, for [self-driving](docs/self-driving-planner.md#building-the-blood-planner), Blood 0.0.26:

```powershell
powershell -ExecutionPolicy Bypass -File tools/get-toolchain.ps1
python tools/blood_driver.py
python tools/build.py
python -m unittest discover -s modpack/tests -v
python tools/modpack.py build --dependencies path\to\modpack-dependencies.zip
```

To [test self-driving without GTA](docs/blood-testing.md), run `python tools/test.py --blood` after installing the two compilers.

For the full local launcher with the same components as a release, run `python tools/modpack.py build --local` and open `dist\local\Play-Coop.cmd`. This also works with uncommitted changes. See [local builds](modpack/README.md#play-a-local-build) for rebuild behavior.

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
