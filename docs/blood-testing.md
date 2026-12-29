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
| Does my Blood code typecheck? | `blood check --offline` in the package folder (below) |
| Can the planner finish 20 generated drives? | `python tools/test.py --blood journey --seed 5000 --trials 20` |
| Where does the planner break? | `python tools/test.py --survey gauntlet --trials 500` |
| Does one planner case pass? | `python tools/test.py --native self-driving/corner-braking` |
| Would the checks catch a bad start position? | `python tools/test.py --mutations self-driving/shift-start --trials 8` |
| What about the saved incidents? | `python -m unittest modpack.tests.test_ride_encounters` |

`--blood NAME` hands the filter and seeds to `blood test`. A name without a match fails. For a mutation, **DETECTED** is the desired result. For thousands of seeds, use `--properties self-driving/journey --seed 0 --trials 1000`: it runs the same tests in one process, in parallel. The incident suite separately tracks [known failures and missing clips](self-driving-tools.md#incident-tests).

### Harder worlds

`gauntlet` combines sharp bends, hills, narrow gaps, clutter, a car that brakes hard and cross traffic in one drive, at levels 1 to 5. The planner is expected to fail some worlds, so ordinary runs leave it out. `--survey` runs every seed, counts failures per level and ingredient and lists the failing seeds. It works with every generated check and always exits with 0 if the survey completed.

A failure counts only if a slow reference driver that knows the course gets through the same world. That driver waits 30 s for the traffic to pass and follows the middle of the gaps at 2.5 m/s. A world it cannot finish may still be possible. Hits by another car while ours stands still are left out as well. To make worlds harder, edit [gauntlet.blood](../modpack/tests/driving/gauntlet.blood); this changes what each seed means. Results are in [gauntlet.md](../results/gauntlet.md).

## Where tests live

| Package | Runs on | Contents |
| --- | --- | --- |
| `modpack/mods/self-driving/blood` | Blood VM | Planner math, for example `clearance_tests.blood` |
| `modpack/tests/driving` | Blood VM | World generators and sample checks, `world_tests.blood` |
| `tools/gameplay_tests/simulator` | Blood VM | Recorded clock and traffic, `clock_tests.blood` |
| `modpack/tests/driving_host` | Blood native | `planner_tests.blood`: the seeded tests of the real planner |

The VM cannot start other programs, and Blood cannot target the game's 32-bit process. The planner tests therefore run natively in a 64-bit host, which starts the 32-bit test program once per seed. Without `BLOOD_CC`, `tools/blood_mingw.c` lets Blood use the repository's LLVM-MinGW instead of the MSVC SDK.

For the edit loop, stay in one VM package:

```powershell
$blood = (Resolve-Path build/blood/bin/blood.exe).Path
Push-Location modpack/tests/driving
& $blood check --offline
& $blood test --engine vm --offline
Pop-Location
```

## Reproduce a failure

A planner failure prints the assertion, the seed and the inputs. Run that seed again:

```powershell
python tools/test.py --blood rollouts --seed 5
```

Drive failures include elapsed `ms` and the smallest `gap-mm` (negative means overlap). In a VM package, copy the printed `rerun:` line. If the test draws from a `std.Tape`, Blood also shrinks the failing draws. Planner worlds are not shrunk: the seed selects the whole world.

To inspect a recorded drive instead of a generated world, follow [capture and replay](self-driving-tools.md#capture-and-replay-rides).

## Add a check

- **Pure math or timing:** add a `test` block to the package's `*_tests.blood` file. Take `(seed: u64, mut t: std.Tape)` and draw inputs from `t` to get shrinking.
- **Real planner:** add the test and its body.
  1. In [planner_tests.blood](../modpack/tests/driving_host/planner_tests.blood), copy an existing test under a new name and tag it `decision` (128 seeds by default) or `drive` (8 seeds), or `hard` to run it only on request.
  2. In [cases.blood](../modpack/tests/driving/cases.blood), export the body. The test `my-road` needs `lab_case_my_road`; a missing export fails the link.

  ```blood
  @export("lab_case_my_road")
  pub fn test_my_road(seed: u32) {
      provide { Native, Driver } {
          let r = stream(seed)
          let w = road(mut r, 0.0, 0.0, 4, 30, 50)
          let t = drive(move w, Motion.default(), 0, 40, true)
          check(b"no-contact", t.worst > -0.05)
          check(b"arrives", t.arrived)
      }
  }
  ```

  Use the supplied stream, not wall time. Changing the order of draws changes old reproducers.
- **Planner interface:** [Planner.cpp](../modpack/tests/driving/Planner.cpp) calls the real `StepPlanner` and `SimulateAxles`. Never substitute a second implementation. The [simulator notes](self-driving-sim.md) explain the two inputs and their limits.
