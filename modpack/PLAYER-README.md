# GTA SA Co-op Pack — Start Here

## Requirements

- Windows, a complete classic GTA San Andreas installation or supported local DVD image, and no running game/server.
- GTA SA 1.0 US: executable size 14,383,616 bytes; SHA-256
  `a559aa772fd136379155efa71f00c47aad34bbfeae6196b0fe1047d0645cbd26`.
  The launcher requires this exact audited build because the shopping
  compatibility and directory limit patches depend on it. It does not supply
  or replace GTA.
- Your original GTA folder does **not** need to be clean and is **never modified**
  (even if it has old mods or Silent's ASI Loader installed). Both players should
  use the same modpack version.
- Keep GTA's frame limiter enabled for Framerate Vigilante's configured 60 FPS limit.

## Optional: install from a local ISO (Windows x64)

In `Play-Coop.cmd`, choose **Install from ISO...**. Select your DVD image and the
compatible executable above (preselected if `gta_sa.exe` sits beside the ISO).
Read the license from the image, check the box if you agree, and click **Install**.
The launcher creates a new `GTA-SA-Base` under the selected parent, then prepares
`instance/` with your selected mods. Click **Play GTA SA** when ready. Keep the
base folder; the instance links to it. Do not distribute either folder.

Allow 8 GiB free including temporary files. This offline importer supports only
one verified 4,231,110,656-byte image (SHA-256
`2cfa6fafc3ec7b8a408a3fbc2198e21d5f55a3d0221c792dcd68444b022db848`).
It uses the bundled unshield 1.8.0 utility (licenses in `unshield.zip`), not the
DVD setup program. It does not install DirectX or register a Windows uninstaller.
For other images, use an existing installation as described below.

## Quick start

Extract this ZIP outside your GTA folder and open **`Play-Coop.cmd`**. The small
package works by itself.

1. Pick your GTA San Andreas 1.0 US folder once. Your original GTA folder is
   **read-only**—the launcher links vanilla base folders (`anim`, `audio`, `data`,
   `models`, `movies`, `text`) into `instance/` via NTFS junctions (0 extra GB of
   disk space) and ignores any leftover mods in your original GTA folder.
2. Check or uncheck optional pack mods (dependencies are managed automatically),
   and optionally click **Open local-mods** to add private/third-party mods under
   `local-mods/scripts/` or `local-mods/modloader/<ModName>/`.
3. Click **Play GTA SA**. Subsequent launches skip rebuilding whenever nothing
   changed.

## Optional assets

Play without extra downloads or add voices, skins, animations, clothing, Mod Loader
and Framerate Vigilante. Close GTA and the server first. Choose **Use ZIP** for a
full v0.5.2 archive, **Use folder** for an extracted pack or its `payload/` folder,
or **Download (542 MiB)**. The launcher checks each imported file and copies it
into the current pack. You can remove the source afterward.

## Updating

Open **Play-Coop.cmd** in the pack you want to update. The launcher checks GitHub
for stable pack releases in the background. Click **Changelog** for release notes,
then **Update to v…** to download, verify, install and restart. Each update
includes all changes since v0.5.2. You can skip releases. The launcher keeps
your installed assets and skips the optional download on lightweight installs.
Close GTA and the server first. Click **Play GTA SA** to refresh your instance.
Your launcher settings, mod selection, supported instance configs and `local-mods/`
carry over. Put custom files in `local-mods/`, as updates replace `payload/`.

**Auto-install** is optional and applies to startup checks. Uncheck **Check on
startup** to check manually. You can keep playing offline or defer an update
until your friends are ready.

## Controls & included features

Press **F9** for the co-op menu. The host creates a server and shares the invite
code; the other player joins using that code. Mouse and car-entry fixes are
included in the co-op client. New configurations default to borderless mode at
your monitor's resolution; you can pick another resolution in GTA's Display
Setup menu (or set `width`/`height` under `[game]` in `instance/coop/coop.ini`).

Hold **Alt** and scroll the mouse wheel to adjust car radio volume in 10% steps
without opening the **Tab** radio wheel. Scroll without Alt to change stations.

Aim at any on-foot pedestrian or stopped/slow driver (**Right Mouse Button**) for
RDR2-style interaction prompts in the bottom-right corner: **R** to Rob/Threaten/Shake
Down (when armed on foot) or Talk, **Y** to Greet, **N** to Antagonize, and **X** to
Defuse or Let Go. When stopped or cruising slowly in a vehicle, prompts also appear
for nearby pedestrians and drivers (**Y** to Greet, **N** to Antagonize, **X** to Talk
or Defuse — leaving **R** free for the car radio). Keybinds and witness settings can
be customized in `instance/scripts/PedRobbery.ini`.

With the **Ask for Ride** sub-mod (`AskForRide.asi`, enabled by default alongside
Pedestrian Robbery), aiming on foot at a stopped or slow driver with a free passenger
seat adds **X** to **Ask for Ride**. Place a marker on the pause map (**ESC -> Map**)
and the driver will take you there (**Y** to toggle Hurry/Slow Down, **N** to Pull
Over/Resume, **X** to Stop & Get Out). Its keys are in `instance/scripts/AskForRide.ini`.

**Self-driving** (`SelfDriving.asi`, enabled by default) also works when you're driving a car
or monster truck or riding a motorcycle or bicycle. Set a map waypoint, release the driving
controls and press **I**.
**Y** toggles Hurry. Press **I** again, steer, brake or accelerate to take over. The AI stops at
the destination and hands control back. The normal open-road target is 90 km/h. The driver
slows for bends and traffic, but can still make mistakes. Be ready to take over.

While the AI drives, press **F6** to cycle between the planned path, alternative paths,
everything the driver sees, and no overlay. This replaces trip recording in earlier versions.
Speeds, arrival radius and keys are in `instance/scripts/SelfDriving.ini`; set
`[Keys] AutoDriveKey=OFF` to disable the shortcut. Settings you changed in an older
`AskForRide.ini` move there by themselves.

**Lively Peds** (optional) adds shoppers, street cleaners, buskers, snack breaks and
umbrellas in the rain. Enable it in the launcher's mod list. To switch off an individual
activity, set `Enabled=0` in its section of `instance/scripts/LivelyPeds.ini`.

Animated 3D city pigeons roam outdoors across San Andreas (`Pigeons.asi`): press
**J** to toss bread crumbs and bond pigeons into loyal allies (they automatically
dive-bomb attackers, obey target commands when you aim and press **K**, cycle
`Support`/`Assault`/`Roost` modes with **K**, and scavenge small cash/health gifts),
or press **L** (or shoot/harm a pigeon) to provoke an angry dive-bombing flock.
Customize flock size, damage, and keybinds in `instance/scripts/Pigeons.ini`.

**Fair Police** is off by default. Enable it on both PCs in the launcher. In free roam,
when an NPC hurts a player or civilian, nearby officers can respond on foot,
from patrol cars or from bikes. Drivers stop and get out, riders dismount, and
passengers can respond when stopped. Officers resume patrol on foot afterward.
Wanted players and existing pursuits take priority. Remove the old Fair Police CLEO
script from any local mods before enabling the native version.

**Gasoline Mod** is off by default. Enable it on both PCs in the launcher for co-op
vehicle fuel consumption, engine stalling when empty, ground/marine/airport refueling,
and portable fuel canisters (**E** on foot near a gas pump to buy a canister for `$150`,
hold **E** for 2 seconds while stopped in or beside a vehicle to refill). Discovered
gas stations appear on the pause map with hover pop-ups and bottom-right labels, and
nearby stations show on the radar. Remove the old CLEO Gasoline Mod scripts before
enabling the native version. Customize burn rates, prices, HUD style, and keys in
`instance/scripts/Gasoline.ini`.

Existing `coop/coop.ini`, `modloader/modloader.ini`, `DirectoryLimits.ini`,
`scripts/WidescreenFix.ini`, `scripts/FairPolice.ini`, `scripts/Gasoline.ini`,
`scripts/PedRobbery.ini`, `scripts/SelfDriving.ini`, `scripts/AskForRide.ini`, and `scripts/Pigeons.ini` inside `instance/` are preserved
automatically across mod toggles and rebuilds.

## CLI usage (optional)

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\Instance.ps1 -BaseGame "D:\Games\GTA San Andreas" -Launch
powershell -NoProfile -ExecutionPolicy Bypass -File .\Instance.ps1 -DisableMods clothing -Launch
powershell -NoProfile -ExecutionPolicy Bypass -File .\Instance.ps1 -Mods core,silentpatch,widescreen -Launch
powershell -NoProfile -ExecutionPolicy Bypass -File .\Instance.ps1 -ForceRebuild
powershell -NoProfile -ExecutionPolicy Bypass -File .\Instance.ps1 -Reset
```

## Updating & resetting

- **Toggle mods or add private mods:** Close GTA San Andreas, open **`Play-Coop.cmd`**,
  adjust checkboxes or edit `local-mods/`, and click **Play GTA SA**. Unchecked
  mods are cleanly excluded from `instance/`.
- **Reset / remove:** Click **Reset Instance** in the launcher (or double-click
  **`Reset-Instance.cmd`**). This safely unlinks base junctions and removes
  `instance/` without ever touching your original GTA folder, `local-mods/`,
  saves, or server progress. You can then delete the extracted pack folder.

## If launch stops

- **Unsupported executable:** this is not the supported GTA SA 1.0 US build. A
  filename or size match alone is insufficient.
- **Stock `vorbisFile.dll` not found:** the launcher checks both `vorbisFile.dll`
  and `vorbisHooked.dll` in your base folder. If neither matches the stock audio
  DLL, point it at a standard GTA SA 1.0 US copy.
- **GTA San Andreas is already running:** close the existing `gta_sa.exe` process
  before launching again (Mod Loader crashes if two GTA SA processes run at once).
- **Damaged package:** if updating doesn't repair it, follow Quick Start in a fresh folder.

## Diagnostics

- Build identity: `instance\coop\modpack-build.json` and client/server startup logs.
- Co-op: `instance\coop\coop.log`, the three previous runs `coop.old.log`, `coop.old2.log` and `coop.old3.log`, and `crash.log`.
- Directory limits adjuster: `%TEMP%\DirectoryLimits.log`.
- Shopping loader: `%TEMP%\ShoppingDatCompatibility.log`.
- Ped robbery mod: `%TEMP%\PedRobbery.log`.
- Self-driving: `%TEMP%\SelfDriving.log`.
- Ask for Ride sub-mod: `%TEMP%\AskForRide.log`.
- Pigeon flock mod: `%TEMP%\Pigeons.log`.
- Fair Police: set `Debug=1` in `instance/scripts/FairPolice.ini` to log decisions in `instance/scripts/FairPolice.log`.
- Gasoline Mod: `instance/scripts/Gasoline.log` (set `Debug=1` in `instance/scripts/Gasoline.ini` for verbose logging).
- Server progress may live in `%LOCALAPPDATA%\SA-COOP\server-data`.
