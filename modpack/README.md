# Maintainer guide

## Repository layout

```text
src/                         Modified SA:COOP client, server and ASI loader
tools/mod_registry.py        Declarative mod catalog, dependency resolver, and auto-discovery
tools/build.py               Compiler driver; auto-discovers C++ mod targets from mod.json
tools/modpack.py             Mod CLI (mods, sync, create-instance, new-mod, add-mod, remove-mod) & release builder
tools/dev.py                 Dev watcher & hot-reload CLI (auto-discovers build.hotReload=true mods)
modpack/mods/                Custom repo-tracked mods (each folder has its own mod.json)
modpack/hot-reload/          Dev-only DevHotReload.asi host & C ABI (release=false in mod.json)
modpack/directory-limits/    Lightweight GTA SA 1.0 US Clothes & Cutscene directory limit adjuster
modpack/widescreen-fix/      Native GTA SA 1.0 US widescreen, Hor+ FOV, and third-person aim alignment ASI
modpack/shopping-compat/     Shopping compatibility shim (registered via mod.json)
modpack/config/              Non-personal defaults
modpack/launcher/            Portable GUI launcher, linked game-instance engine, reset & play scripts
modpack/dependencies.json    Audited third-party mod metadata, dependencies, versions and credits
modpack/dependencies.lock.json Exact file and dependency-archive SHA-256 values
modpack/tests/               Registry, sync, installer and package regression tests
.modpack-cache/              Ignored third-party dependency cache
.modpack-dev.json            Ignored local dev game path & active mod selection
dist/                        Ignored release output
```

## Play a local build

Install both compilers once in this worktree using the first two commands in [Build a release](#build-a-release). Self-driving uses [Blood](../docs/self-driving-planner.md#building-the-blood-planner) at build time only.

```powershell
python tools/modpack.py build --local
.\dist\local\Play-Coop.cmd
```

This stages the full release launcher, pinned assets and all release components from the current worktree, including uncommitted changes. It skips ZIP creation. Choose the base GTA folder once and use **Play GTA SA**. The launcher applies the selected mods to `dist/local/instance/`. Keep SilentPatch enabled for the release's display initialization.

Repeat `build --local` after edits, then use **Play-Coop.cmd** again. The build preserves `launcher-config.json`, `local-mods/` and `instance/`. The launcher refreshes the instance when its inputs change and keeps personal INIs. Update checks start disabled for local builds. `create-instance` and `sync` remain available for isolated tests with a specific mod set.

## Build a release

```powershell
powershell -ExecutionPolicy Bypass -File tools/get-toolchain.ps1
python tools/blood_driver.py
python tools/modpack.py verify
python tools/modpack.py build
```

The prepared local checkout already has the pinned cache. On a fresh clone:

```powershell
python tools/modpack.py build --dependencies "path\to\modpack-dependencies.zip"
# Or, after the initial dependency release is hosted:
python tools/modpack.py build --repository OWNER/REPOSITORY
```

`dist/GTA-SA-Coop-Pack-<version>/` is the complete local test folder. The ZIP
is both a lightweight install and a cumulative launcher update. Its first build caches the small v0.5.2
manifest archive from GitHub after checking its pinned SHA-256. Use `--no-zip`
to stage the folder without fetching that archive.

Release builds require a clean worktree. `--allow-dirty` is for development
packages and marks their build identity explicitly. The pack version comes
from `modpack/version.json`; co-op's version/protocol remain upstream-compatible.
Build identity appears in startup logs and `coop/modpack-build.json`.

ZIP entries have stable order, timestamps and permissions. Dependency archives
reproduce their pinned checksum. Compiler outputs are not promised to be
bit-for-bit identical across different toolchain/platform versions.

## Fast dev iteration & mod management

Every mod is declared in a single place:
- **Custom repo mods** live under `modpack/mods/<id>/mod.json` (or `modpack/<dir>/mod.json`). `tools/build.py`, `tools/modpack.py`, and `tools/dev.py` auto-discover them with no manual script edits.
- **Third-party pinned mods** live in `modpack/dependencies.json` + `modpack/dependencies.lock.json`.

Common commands:

```powershell
# List all registered mods and built-in profiles
python tools/modpack.py mods

# Fast incremental build & sync to your local GTA folder (remembers --game in .modpack-dev.json)
python tools/modpack.py sync --game "C:\Games\GTA San Andreas"
python tools/modpack.py sync --disable clothing            # cleanly removes disabled mod files
python tools/modpack.py sync --enable clothing --restart   # rebuilds, syncs, and relaunches GTA SA
python tools/modpack.py sync --profile minimal             # core SA:COOP only
python tools/modpack.py status                             # inspect enabled/disabled mods

# Scaffold a new custom C++ ASI mod (add --hot-reload for live in-game hot-reloading)
python tools/modpack.py new-mod my-feature --name "My Feature" --with-ini --hot-reload

# Import a downloaded third-party mod (.zip, folder, or single .asi) into pinned dependencies
python tools/modpack.py add-mod path\to\CoolMod.zip --id cool-mod --dest "modloader/Cool Mod"

# Remove a mod cleanly (checks no other mod depends on it)
python tools/modpack.py remove-mod cool-mod
```

Secondary git worktrees automatically reuse the main worktree's `toolchain/llvm-mingw` and read-only `.modpack-cache` when local copies are absent.

## Dev hot-reloading (custom ASI mods & INI configs)

Iterate on any custom ASI mod declaring `"hotReload": true` in its `mod.json` (and its INI configs) while GTA San Andreas stays open:

```powershell
# 1. One-time setup: installs dev-only DevHotReload.asi (shares --game in .modpack-dev.json)
python tools/dev.py setup --game "C:\Games\GTA San Andreas"

# 2. Launch GTA SA once, then start the live watcher
python tools/dev.py watch

# Useful shortcuts:
python tools/dev.py watch --target my-feature --debug   # watch one mod (-O0 faster builds)
python tools/dev.py deploy --target client --restart    # rebuild coop.asi, restart GTA SA, and apply
python tools/dev.py status                              # inspect registry & deployed hot-reload mods + log tail
python tools/dev.py teardown                            # remove DevHotReload.asi and restore static layout
```

How it works:
- `tools/dev.py` reads hot-reloadable mods automatically from `tools/mod_registry.py` (`mod_registry.hot_reload_mods()`) and watches `mod.json` files live—no manual registration required.
- `DevHotReload.asi` (`modpack/hot-reload/mod.json`, `"release": false`) installs the GTA SA frame/HUD hooks once and shadow-copies DLLs from `scripts/hotreload/` into `scripts/hotreload/.shadow/`, so source binaries on disk are never locked.
- Saving a C++ file triggers an incremental build + atomic deploy -> GTA SA reloads the mod live on the next frame with a top-center HUD banner (`RELOADED MyFeature (#2)`).
- Saving a mod's `.ini` config reloads config live without unloading the DLL.
- Press **`Ctrl+F10`** in-game anytime to force-reload all mods and reset their state.
- `DevHotReload.asi` is strictly dev-only (`"release": false`, `"defaultEnabled": false`) and is never packaged into player release ZIPs.

## First push and publication

1. Create your empty GitHub repository (suggested name: `gta-sa-coop-pack`).
2. Keep the original project remote named `upstream`; add your repository as `origin`:

   ```powershell
   git remote add origin https://github.com/YOUR-NAME/gta-sa-coop-pack.git
   git push -u origin main
   ```

3. Create a GitHub Release tagged **`modpack-dependencies-v1`** and attach the
   locally generated **`dist/modpack-dependencies.zip`**. This seeds the exact
   third-party bytes for fresh-clone/CI builds; authors' notices are retained
   and dependency provenance is in `dependencies.json`/`CREDITS.md`.
   Redistribution terms are component-specific; the repository's MIT license
   does not relicense third-party mods or assets.
4. Keep the [v0.5.2 base release](https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack/releases/tag/pack-v0.5.2)
   available. The launcher pins its full ZIP for repairs. The builder reads the
   identical manifest from its smallest update ZIP. Keep both assets immutable.
5. After the gameplay smoke checks, push `pack-v<version>` matching `version.json`.
   The workflow publishes only `GTA-SA-Coop-Update-<version>.zip` and `.zip.sha256`.
   The ZIP contains all non-asset files and changes to optional assets relative to
   v0.5.2. The full manifest marks optional files with `asset` and lists their
   dependent mods in `assetComponents`. Removed files drop out during staging.

These are publication instructions, not steps performed by local preparation.
The first push's ordinary CI builds/checks source without needing the dependency
release. Full modpack CI requires that initial dependency asset.

## Dependency updates

Normal builds never read an installed game. The initial lock was created by an
explicit `snapshot` of allowlisted mods from the audited setup. It excludes
the GTA executable, base archives, saves, logs, disabled plugins and backups.
The snapshot includes the clothing replacement archive under Mod Loader, not
the base game's `models/player.img`.

To deliberately refresh dependencies:

1. Prepare and gameplay-test an isolated installation.
2. Back up the current lock/cache, remove those old generated files locally.
3. Update versions/selectors in `dependencies.json`.
4. Run `python tools/modpack.py snapshot --game "path\to\audited-game"`.
5. Review the lock diff and supplied credits; bump `dependencyRelease` and
   modpack version, then commit.
6. Publish the new pinned dependency archive under the new dependency tag.

The release builder only copies exact locked dependency files, source-controlled
co-op asset directories, source-built binaries, notices and curated defaults.
Symbols are kept in `build/release/bin` for debugging, not shipped in the player ZIP.

Clothing and cutscene directory limits are handled by our repo-built
`DirectoryLimits.asi` (`modpack/directory-limits/`, default 800/800) instead of
fastman92 Limit Adjuster, avoiding third-party startup popups while keeping
`dependencies.lock.json` compatible with the `modpack-dependencies-v1` archive.

## Launcher & linked instance behavior

The player release ships the portable GUI Launcher (`Play-Coop.cmd` -> `Launcher.ps1` -> `Instance.ps1`).
Instead of modifying the user's GTA San Andreas folder, `Instance.ps1` verifies the audited 1.0 US
`gta_sa.exe` and stock `vorbisFile.dll`/`vorbisHooked.dll`, links base asset folders (`anim`, `audio`,
`data`, `models`, `movies`, `text`) into `instance/` via NTFS junctions (0 extra GB, no elevation
needed), hardlinks/copies vanilla root binaries, copies only the selected verified payload files, and
optionally overlays private third-party mods from `local-mods/`.

Rebuilding or resetting (`Reset-Instance.cmd`) unlinks all directory junctions first via
`[IO.Directory]::Delete($path, $false)` so neither the base GTA folder nor `local-mods/` can ever be
modified or deleted. Personal configs (`coop/coop.ini`, `modloader/modloader.ini`, `DirectoryLimits.ini`,
`scripts/WidescreenFix.ini`, `scripts/FairPolice.ini`, `scripts/Gasoline.ini`, `scripts/PedRobbery.ini`, `scripts/SelfDriving.ini`, `scripts/AskForRide.ini`, `scripts/Pigeons.ini`) are preserved across rebuilds, and an input fingerprint
cache skips rebuilding when nothing changed.

## Known follow-up work

- The shopping shim retains its tested `DllMain` loading sequence. Moving
  `LoadLibraryW` out of loader-lock context needs a separate initialization-order
  design and gameplay regression test.
- Wider executable compatibility needs code-level validation, not just relaxing
  the installer's hash check.
- Full gameplay and two-player testing remain interactive.
