# Install GTA SA Co-op Pack

## Requirements

- Windows, a complete classic GTA San Andreas installation, and no running game/server.
- GTA SA 1.0 US: executable size 14,383,616 bytes; SHA-256
  `a559aa772fd136379155efa71f00c47aad34bbfeae6196b0fe1047d0645cbd26`.
  The installer intentionally supports this exact audited build, because the
  shopping compatibility fix depends on it. It does not supply or replace GTA.
- A clean game copy is recommended. Both players should install the same modpack version.
- Keep GTA's frame limiter enabled for Framerate Vigilante's configured 60 FPS limit.

## Quick start with the Launcher (Recommended)

Extract the entire release ZIP anywhere **outside** your GTA San Andreas folder
(for example `C:\Games\GTA-SA-Coop-Pack`), then double-click **`Play-Coop.cmd`**:

1. Pick your GTA San Andreas 1.0 US folder once. Your original GTA folder is
   **never modified**—the launcher links vanilla base folders into `instance/`
   with 0 extra GB of disk space and completely ignores any leftover/unclean mods
   sitting in your original GTA folder.
2. Check/uncheck optional pack mods (dependencies are managed automatically), and
   optionally click **Open local-mods** to drop private/third-party mods into
   `local-mods/scripts/` or `local-mods/modloader/<ModName>/`.
3. Click **Play GTA SA**. Subsequent launches skip rebuilding whenever nothing
   changed. Use **Reset Instance** (or **`Reset-Instance.cmd`**) anytime to
   cleanly remove `instance/` without touching your original GTA folder or
   `local-mods/`.

## Alternative: Direct install into your GTA folder

If you prefer installing directly into your GTA folder instead of using the
Launcher, run **`Setup.cmd`**, select the GTA folder, and choose which optional
mods to enable in the checkbox picker (dependencies are selected automatically).
If the directory needs administrator access, Windows may ask for elevation.
Start **`Play-Modpack.cmd`** from the game folder normally (not as administrator).

Press **F9** for the co-op menu. The host creates a server and shares the invite
code; the other player joins using that code. Mouse and car-entry fixes are
included in the co-op client. New configurations default to borderless mode at
your monitor's resolution; you can pick another resolution in GTA's Display
Setup menu (or set `width`/`height` under `[game]` in `coop/coop.ini`).

Aim at any on-foot pedestrian or stopped/slow driver (**Right Mouse Button**) for
RDR2-style interaction prompts in the bottom-right corner: **R** to Rob/Threaten/Shake
Down (when armed on foot) or Talk, **Y** to Greet, **N** to Antagonize, and **X** to
Defuse, Ask for Ride (when aiming at a driver with a free seat), or Let Go. During a
ride, place a marker on the pause map (**ESC → Map**) and the driver will drive you
there (**Y** to toggle Hurry/Slow, **X** to Stop & Get Out). When stopped or cruising
slowly in a vehicle, prompts also appear for nearby pedestrians and drivers (**Y** to
Greet, **N** to Antagonize, **X** to Talk or Defuse — leaving **R** free for the car
radio). Keybinds and witness settings can be customized in `scripts/PedRobbery.ini`.

Animated 3D city pigeons roam outdoors across San Andreas (`Pigeons.asi`): press
**J** to toss bread crumbs and bond pigeons into loyal allies (they automatically
dive-bomb attackers, obey target commands when you aim and press **K**, cycle
`Support`/`Assault`/`Roost` modes with **K**, and scavenge small cash/health gifts),
or press **L** (or shoot/harm a pigeon) to provoke an angry dive-bombing flock.
Customize flock size, damage, and keybinds in `scripts/Pigeons.ini`.

The setup verifies the full payload before making changes and backs up every
file it replaces. Existing `coop/coop.ini`, `modloader/modloader.ini`,
`DirectoryLimits.ini`, `scripts/PedRobbery.ini`, and `scripts/Pigeons.ini` are
preserved. Other supplied INIs are installed with the pack's tested values.

## Check without installing & CLI mod selection

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\Install.ps1 -GamePath "C:\Games\GTA San Andreas" -CheckOnly
powershell -NoProfile -ExecutionPolicy Bypass -File .\Install.ps1 -GamePath "C:\Games\GTA San Andreas" -DisableMods clothing
powershell -NoProfile -ExecutionPolicy Bypass -File .\Install.ps1 -GamePath "C:\Games\GTA San Andreas" -EnableMods clothing
powershell -NoProfile -ExecutionPolicy Bypass -File .\Install.ps1 -GamePath "C:\Games\GTA San Andreas" -Mods core,silentpatch,widescreen
```

## Enable/disable mods, update, or uninstall

- **Toggle mods or update in place:** Close GTA San Andreas and run **Setup.cmd**
  again against the same game folder. Your currently enabled mods are pre-checked;
  unchecking an optional mod removes its files cleanly (any edited INI files are
  backed up under `modified\`), and newer releases update in place without needing
  to uninstall first.
- **Full uninstall:** Run **Uninstall.cmd** and select the same game folder. The
  uninstaller restores your original pre-modpack files and removes all files added
  by the pack. Files modified since installation are copied to the transaction's
  `modified` folder before restoration/removal.

Receipts, backups and recovered files remain under:
`<game>\.gta-sa-coop-pack\transactions\<id>\`.

The installer does not manage or remove saves, server progress, player profiles,
or runtime-generated logs. It leaves empty directories in place.
If installation is interrupted (for example by a power failure), run
**Uninstall.cmd** to recover from its recorded transaction.

## If setup stops

- **Unsupported executable:** this is not the supported game build; no files
  were installed. A filename or size match alone is insufficient.
- **Duplicate plugin:** move the reported old copy outside the game folder.
  `ShoppingDatLimitAdjusterSA.asi` must not load separately: this pack loads
  the renamed DLL through its compatibility ASI.
- **Different ASI loader:** use a clean game copy. Setup does not guess whether
  another loader supports this pack's startup sequence.
- **VirtualStore:** old Windows programs can have redirected settings under
  `%LOCALAPPDATA%\VirtualStore\Program Files (x86)\Rockstar Games\GTA San Andreas`.
  Back these up. Using a writable game copy outside Program Files avoids the
  old directory's redirected settings. Setup does not silently delete them.
- **Damaged package:** extract a fresh copy. Do not mix files from different releases.
- **Already installed:** rerunning the same installer verifies managed files
  and does not create another layer of backups.

## Diagnostics

- Build identity: `<game>\coop\modpack-build.json` and client/server startup logs.
- Co-op: `<game>\coop\coop.log`, `coop.old.log`, `crash.log`; Windows may redirect
  these to VirtualStore if the game is under Program Files.
- Directory limits adjuster: `%TEMP%\DirectoryLimits.log`.
- Shopping loader: `%TEMP%\ShoppingDatCompatibility.log`.
- Ped robbery mod: `%TEMP%\PedRobbery.log`.
- Pigeon flock mod: `%TEMP%\Pigeons.log`.
- Server progress may live in `%LOCALAPPDATA%\SA-COOP\server-data`.

Back up saves before gameplay testing. Automated installer tests do not replace
testing clothing shops and a two-player session on your machines.
