# GTA SA Co-op Pack

A multiplayer modpack for **classic GTA San Andreas (Windows)**, built on [SA:COOP](https://github.com/Karimov-Akbar/sa-coop).

## Requirements

- A working Windows installation of **GTA San Andreas 1.0 US** (`gta_sa.exe`, `14,383,616` bytes, SHA-256 `a559aa772fd136379155efa71f00c47aad34bbfeae6196b0fe1047d0645cbd26`).
- The game itself is not included. Unmodified Steam/Rockstar Launcher builds, other versions, and Definitive Edition are rejected before installation—Setup does not downgrade or replace `gta_sa.exe`.
- A writable folder outside `Program Files` (such as `C:\Games\GTA San Andreas`) is recommended. Every player should install the same release version.

## Install & Play

1. Download `GTA-SA-Coop-Pack-<version>.zip` from **Releases** (not GitHub's "Source code" ZIP) and extract it.
2. Close GTA San Andreas if it is running, double-click **`Setup.cmd`**, and select your GTA San Andreas folder.
   - Setup verifies your `gta_sa.exe` and the pack payload, backs up any replaced files, and installs the modpack.
3. Run **`Play-Modpack.cmd`** in your game folder to start the game.
4. Press **F9** in-game to host or join a co-op session.

See [modpack/PLAYER-README.md](modpack/PLAYER-README.md) for troubleshooting and extra options (such as `-CheckOnly` dry-run verification).

## Uninstall & Update

1. Close GTA San Andreas and double-click **`Uninstall.cmd`** from the extracted release folder.
2. Select the same GTA San Andreas folder.
   - Removes files added by the pack and restores the original backed-up files.
   - Any pack files you modified after installation are preserved under `<game>\.gta-sa-coop-pack\transactions\<id>\modified\`.
   - Saves, server progress, and player profiles are not touched.
3. To update to a newer release, run **`Uninstall.cmd`** first, then run **`Setup.cmd`** from the new release.

## Included

- **Modified SA:COOP 0.3.5** (protocol 67): menu mouse input and occupied-seat car-entry fixes, borderless window defaults with automatic monitor resolution.
- **Core fixes & limits**: SilentPatch, Widescreen Fix, Framerate Vigilante (60 FPS, keep GTA's frame limiter on), Mod Loader, fastman92 Limit Adjuster 7.6.
- **Content & gameplay mods**: Authentic Clothing Pack V2 with `ShoppingDatLimitAdjuster` compatibility loader, and `PedRobbery.asi` (aim at pedestrians for `[R]` Rob/Threaten, `[Y]` Greet, `[N]` Antagonize, `[X]` Defuse).

## Building from Source

Requires Windows, Git, Python 3.11+, and the project's LLVM-MinGW toolchain:

```powershell
powershell -ExecutionPolicy Bypass -File tools/get-toolchain.ps1
python tools/build.py
python -m unittest discover -s modpack/tests -v
python tools/modpack.py build --dependencies path\to\modpack-dependencies.zip
```

For fast local mod iteration (live hot-reloading of `PedRobbery.asi`, future custom ASI mods and INI configs without restarting GTA SA):

```powershell
python tools/dev.py setup --game "C:\Games\GTA San Andreas"
python tools/dev.py watch
```

See [modpack/README.md](modpack/README.md) for maintainer and release instructions.

## License & Credits

The SA:COOP source license is preserved in [LICENSE](LICENSE). Third-party mods and assets retain their respective licenses and credits—see [modpack/CREDITS.md](modpack/CREDITS.md).
