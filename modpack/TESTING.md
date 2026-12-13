# Release smoke checks

Record results for each release; this list is not a claim that gameplay was tested.

## Automated

```powershell
python tools/fsd_check.py
python tools/i18n_check.py
python -m unittest discover -s modpack/tests -v
python tools/modpack.py verify
python tools/modpack.py build
```

Tests create disposable fixture directories and never touch the live game.

## Interactive, two PCs

- Extract the small ZIP outside the GTA folder (including a path with spaces) and launch without optional assets. Then import the v0.5.2 ZIP or extracted folder and confirm the extra mods appear. The staged `dist/GTA-SA-Coop-Pack-<version>/` already has all assets.
- Point **Base GTA Folder** at a supported GTA SA 1.0 US copy (clean or unclean) and click **Play GTA SA**; confirm the original GTA folder is untouched and the modpack version/commit appear in `instance\coop\coop.log`.
- Verify F9 hosting, invitation and joining with matching pack versions.
- Check menu mouse input (Esc/F9/Alt-Tab) and occupied-seat car entry (passenger redirect instead of carjacking).
- Visit clothing stores; buy and equip new items, leave the store, save and reload.
- Check `%TEMP%\ShoppingDatCompatibility.log` says loaded and protections restored, and `%TEMP%\DirectoryLimits.log` says APPLIED.
- Confirm borderless display at monitor resolution, Display Setup resolution switching, widescreen HUD and Framerate Vigilante with limiter on.
- Run a story mission together and save/load both players' progress.
- Toggle a mod off in `Play-Coop.cmd` and relaunch; confirm its `.asi` is removed and `coop.ini` is preserved.
- Click **Reset Instance** (or run `Reset-Instance.cmd`); verify `instance/` is removed while the original GTA folder, `local-mods/`, and saves remain untouched.
