# SelfDriving + GPS for GTA San Andreas

Set a waypoint, see the route on your radar, and let the AI drive your car or bike there.

For **classic GTA San Andreas 1.0 US on Windows**, with or without SA:COOP. Not for Definitive Edition.

## Install by drag and drop

1. Close the game. If you don’t already have an ASI loader, install the **32-bit (x86)** version of [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases/latest).
2. Open the **SelfDriving release ZIP**, not the source code ZIP.
3. Drag the `scripts` folder into the folder containing `gta_sa.exe`. Merge folders if asked. If you’re updating, back up your `SelfDriving.ini` first.
4. Start the game as usual.

## Drive

Get in a car or monster truck, or get on a motorcycle or bicycle. Set a waypoint on the pause map, then return to the game. Release the driving controls and press **I** to start. Press **Y** to change speed, and **F6** to change how much you see of what the driver is thinking.

The driver can make mistakes. **Steer, brake, or press I again** to take over.

## Build it yourself (optional)

On 64-bit Windows:

1. Install [Python 3.11 or newer](https://www.python.org/downloads/windows/) and [Rust](https://rustup.rs). You don’t need Visual Studio, even if the Rust installer offers it.
2. Download the [llvm-mingw ZIP](https://github.com/mstorsjo/llvm-mingw/releases) ending in `-ucrt-x86_64.zip`. Extract it so the compiler’s `bin` folder is at `toolchain\llvm-mingw\bin` inside the source folder.
3. Open PowerShell in the folder containing `build.py` and run:

```powershell
python build.py --package
```

This creates a ZIP in `dist`. Install it using the steps above. The first build also downloads the exact Rust version it needs.

Based on [GTA SA Co-op Pack](https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack) by Karimov-Akbar and contributors. [Compatibility](COMPATIBILITY.md) · [MIT license](LICENSE)
