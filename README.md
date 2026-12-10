# GTA SA Co-op Pack

A multiplayer modpack for **classic GTA San Andreas on Windows**, built on
[SA:COOP](https://github.com/Karimov-Akbar/sa-coop). One repository contains the
modified co-op client/server, shopping compatibility fix, installer and release tooling.

## Play

1. Download `GTA-SA-Coop-Pack-<version>.zip` from this repository's **Releases**
   (not GitHub's "Source code" ZIP).
2. Extract it and double-click **Setup.cmd**.
3. Select your GTA San Andreas folder. Setup checks compatibility, installs the
   complete pack and backs up affected files.
4. Run **Play-Modpack.cmd** in the game folder. Press **F9** to host or join.

Each player installs the same release. The game itself is not included.

**Supported executable:** the audited GTA SA 1.0 US executable, 14,383,616 bytes,
SHA-256 `a559aa772fd136379155efa71f00c47aad34bbfeae6196b0fe1047d0645cbd26`.
Other executables, unmodified Steam/Launcher editions and Definitive Edition are
rejected before installation. Setup does not replace or downgrade the game.
Use a writable game location such as `C:\Games\GTA San Andreas` where possible.

[Player instructions and uninstall](modpack/PLAYER-README.md)

## Included

- Modified SA:COOP 0.3.5: persistent menu mouse input and occupied-player-seat car-entry fixes.
- SilentPatch, archived Widescreen Fix and Framerate Vigilante (60 FPS).
- Mod Loader, Authentic Clothing Pack V2 and fastman92 Limit Adjuster 7.6.
- ShoppingDatLimitAdjuster with our source-built compatibility loader.
- Borderless-window defaults with automatic monitor resolution and in-game Display Setup resolution switching, exact-file checksums and transactional installation.

Modpack **0.1.0** has its own version. Co-op protocol remains **67**.
Client and server startup logs identify the modpack version and source commit.
See [credits](modpack/CREDITS.md) and [upstream gameplay documentation](README.upstream.md).

## Build and contribute

Requires Windows, Git, Python **3.11+**, and the project's LLVM-MinGW compiler.

```powershell
powershell -ExecutionPolicy Bypass -File tools/get-toolchain.ps1
python tools/build.py
python tools/fsd_check.py
python tools/i18n_check.py
python -m unittest discover -s modpack/tests -v
python tools/modpack.py build --dependencies path\to\modpack-dependencies.zip
```

Binary third-party dependencies live in a checksum-pinned cache/release asset,
not Git history. Your locally prepared checkout already has this cache.
The [maintainer guide](modpack/README.md) explains fresh clones, dependency updates,
the first GitHub push and release automation.

## Verification status

Automated checks cover builds, package validation and installer recovery using
isolated fixture directories. They do not prove multiplayer gameplay stability.
Run the [mouse](docs/MOUSE-FIX-TESTING.md), [car-entry](docs/CAR-ENTRY-TESTING.md)
and [release smoke checks](modpack/TESTING.md) on two PCs before marking a release stable.

The original SA:COOP source license is preserved in [LICENSE](LICENSE).
Third-party assets and mods retain their authors' respective terms and credits.
