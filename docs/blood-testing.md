# Test self-driving without GTA

Run from the repository root in PowerShell. Use Windows and Python 3.11 or newer. No game, save, server or administrator rights are needed.

**Once per checkout:**

```powershell
powershell -ExecutionPolicy Bypass -File tools/get-toolchain.ps1
python tools/blood_driver.py
```

**After an edit:**

```powershell
python tools/test.py --blood
```

This runs the native self-driving suite (including generated drives), Blood VM tests and short recorded-simulator fixtures. The first run compiles the tools. Later runs reuse unchanged objects. A nonzero exit means a failure or a setup problem.

## Run just what you need

| Question | Command |
| --- | --- |
| Does one planner case pass? | `python tools/test.py --native self-driving/corner-braking` |
| Can it finish 20 generated drives? | `python tools/test.py --properties self-driving/journey --seed 5000 --trials 20` |
| Which properties are available? | `python tools/test.py --list-native \| Select-String '^self-driving/property-'` |
| Would the checks catch a bad start position? | `python tools/test.py --mutations self-driving/shift-start --trials 8` |
| What about the saved incidents? | `python -m unittest modpack.tests.test_ride_encounters` |

Use the short name after `--properties`: `property-boxed-in` becomes `self-driving/boxed-in`. A mutation changes an isolated copy under `build/`; **DETECTED** is the desired result. The incident suite separately tracks [known failures and missing clips](self-driving-tools.md#incident-tests).

## Reproduce a failure

Copy the printed `Rerun:` command, for example:

```powershell
python tools/test.py --properties self-driving/journey --seed 5007 --trials 1
```

The property name and seed select one world. The runner reports the lowest failing seed, even if a later worker finishes first. It rechecks that seed in a fresh process. Open the printed `build/test-runs/…` folder for the assertion, expected/actual values and inputs. Drive failures include elapsed `ms` and the smallest `gap-mm` (negative means overlap). A setup error is not evidence that the planner failed.

To inspect a recorded drive instead of a generated world, follow [capture and replay](self-driving-tools.md#capture-and-replay-rides).

## Add a check

- **Pure math or timing:** add a `test "…"` beside the Blood function. For a fast VM-only loop, enter `modpack/tests/driving`, `tools/gameplay_tests/simulator` or `modpack/mods/self-driving/blood` and run `../../../build/blood/bin/blood.exe test --engine vm --offline` from the first two, or `../../../../build/blood/bin/blood.exe test --engine vm --offline` from the planner.
- **Generated drive:** in [cases.blood](../modpack/tests/driving/cases.blood), register a unique `property-…` name, numeric ID and default trial count. Dispatch that ID in `run`. Use `road` or an existing generator, then `drive` and `check`. For example, inside a new branch of `run`:

  ```blood
  let w = road(mut r, 0.0, 0.0, 4, 30, 50)
  let t = drive(move w, move m, 0, 40, true)
  check(b"no-contact", t.worst > -0.05)
  check(b"arrives", t.arrived)
  ```

  Use the supplied stream, not wall time. Changing the order of draws changes old reproducers. Keep labels lowercase and hyphenated. Use `Report.input(b"name", value)` for an integer diagnostic.
- **Planner integration:** use the real planner through [Planner.cpp](../modpack/tests/driving/Planner.cpp). Never substitute a second implementation for `StepPlanner` or `SimulateAxles`. The [simulator notes](self-driving-sim.md) explain the two inputs and their limits.
