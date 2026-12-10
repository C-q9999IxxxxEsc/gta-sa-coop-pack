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

Tests create disposable fixture directories, never install into the live game.
The real release can also be preflighted with `Install.ps1 -CheckOnly`.

## Interactive, two PCs

- Install on a separate clean supported GTA copy, including a path containing spaces.
- Start through Play-Modpack.cmd; confirm the modpack version/commit in coop.log.
- Verify F9 hosting, invitation and joining with matching pack versions.
- Check menu mouse input (Esc/F9/Alt-Tab) and occupied-seat car entry (passenger redirect instead of carjacking).
- Visit clothing stores; buy and equip new items, leave the store, save and reload.
- Check the shopping diagnostic says loaded and protections restored.
- Confirm borderless display at monitor resolution, Display Setup resolution switching, widescreen HUD and Framerate Vigilante with limiter on.
- Run a story mission together and save/load both players' progress.
- Uninstall; verify prior files return and saves/server profiles remain.

Test Program Files/elevation and VirtualStore migration separately from the
normal writable-folder installation. Automatic tests cannot exercise Windows
UAC consent or the actual game's plugin initialization.
