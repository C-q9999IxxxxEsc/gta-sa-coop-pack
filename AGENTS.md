# GTA SA Co-op Pack

- Target classic GTA San Andreas 1.0 US on Windows. Verify native addresses and field offsets against that executable.
- Core co-op code lives in `src/client`, `src/server`, and `src/common`. Optional gameplay mods live in `modpack/mods/`.
- Run `python tools/build.py client` for client changes or `python tools/build.py` for all targets. Close GTA and the co-op server before running `python -m unittest discover -s modpack/tests`.
- Treat `build/` and `dist/` as generated output. Test in a managed instance and keep the original GTA installation untouched.
- For NPC behavior, trace assignment, interruption, completion and [return to ambient tasks](docs/troubleshooting.md#npcs-standing-still-after-a-scripted-task-10-us). When porting CLEO scripts, identify what their cleanup restores before replacing or omitting it.

For gameplay bugs, follow the [troubleshooting guide](docs/troubleshooting.md).
