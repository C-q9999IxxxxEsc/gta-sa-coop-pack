# Test self-driving without GTA

Run from the repository root in PowerShell. Use Windows and Python 3.11 or newer. No game, save, server or administrator rights are needed.

**Once:** install [Rust](https://rustup.rs) (its installer may offer Visual Studio's build tools; they are not needed) and, in each checkout, the C++ compiler:

```powershell
powershell -ExecutionPolicy Bypass -File tools/get-toolchain.ps1
```

The first build downloads the Rust version and 32-bit target pinned in [rust-toolchain.toml](../modpack/mods/self-driving/rust-toolchain.toml).

**After an edit:**

```powershell
python tools/test.py --driving
```

This runs the generated drives, planner tests, C++ driver and hook tests, waypoint GPS suite and short recorded-simulator fixtures. The first run compiles the tools. Later runs reuse unchanged objects. A nonzero exit means a failure or a setup problem.

## Run just what you need

| Question | Command |
| --- | --- |
| Can the planner finish 20 generated drives? | `python tools/test.py --properties self-driving/journey --seed 5000 --trials 20` |
| Where does the planner break? | `python tools/test.py --survey gauntlet --trials 500` |
| Do the planner's tests pass? | `python -m unittest modpack.tests.test_driving_lab.DrivingLabTests.test_rust` |
| Do the settings and routes in C++ work? | `python tools/test.py --native self-driving/config` |
| Would the checks catch a one-metre error in the first planned position? | `python tools/test.py --mutations self-driving/shift-start --trials 8` (expect `DETECTED`) |
| What about the saved incidents? | `python -m unittest modpack.tests.test_ride_encounters` |

A name without a match fails. The incident suite separately tracks [known failures and missing clips](self-driving-tools.md#incident-tests).

### Harder worlds

`gauntlet` combines sharp bends, hills, narrow gaps, clutter, a car that brakes hard and cross traffic in one drive, at levels 1 to 5. The planner is expected to fail some worlds, so ordinary runs leave it out. `--survey` runs every seed, counts failures per level and ingredient and lists the failing seeds. It works with every generated check and always exits with 0 if the survey completed.

A failure counts only if a slow reference driver that knows the course gets through the same world. That driver waits 30 s for the traffic to pass and follows the middle of the gaps at 2.5 m/s. A world it cannot finish may still be possible. Hits by another car while ours stands still are left out as well. To make worlds harder, edit [gauntlet.rs](../modpack/tests/driving/src/gauntlet.rs); this changes what each seed means. Results are in [gauntlet.md](../results/gauntlet.md).

## Where tests live

| Folder | Contents |
| --- | --- |
| [`modpack/tests/driving/tests`](../modpack/tests/driving/tests) | Tests of the planner by subject: `vehicle`, `lattice`, `scenery`, `traffic`, `trajectory`, `manoeuvre`, `driving`, and `records` for what C++ passes in |
| [`modpack/tests/driving/src`](../modpack/tests/driving/src) | World generators, the checks and the seeded properties in `cases.rs`. [planner.rs](../modpack/tests/driving/src/planner.rs) puts the real planner and car model into a generated world |
| [`tools/gameplay_tests/simulator/src`](../tools/gameplay_tests/simulator/src) | `rides`, which replays recordings, with unit tests for its clock and traffic |
| [`test_self_driving.cpp`](../modpack/tests/test_self_driving.cpp) | Settings, routes and handing over the controls, which are C++ |

Everything is built for 32-bit Windows, like the mod in the game. The mod's own repository has no tests.

## Reproduce a failure

A planner failure prints the assertion, the seed and the inputs. Run that seed again:

```powershell
python tools/test.py --properties self-driving/rollouts --seed 5 --trials 1
```

Drive failures include elapsed `ms` and the smallest `gap-mm` (negative means overlap). The seed selects the whole world.

To inspect a recorded drive instead of a generated world, follow [replay existing rides](self-driving-tools.md#replay-existing-rides).

## Add a check

- **One situation:** add a `#[test]` to the matching file in `tests`. `tests/common` builds small roads, cars and walls.
- **Many worlds:** write the property in [cases.rs](../modpack/tests/driving/src/cases.rs) and add it to `CASES`, with the seeds an ordinary run takes: 128 for a single decision, 8 for a drive, or 0 to run it only on request.

  ```rust
  fn my_road(seed: u32) {
      let w = road(&mut Stream::new(seed), 0.0, 0.0, 4, 30, 50);
      let trip = drive(&w, &Motion::default(), false, 40, true);
      check("no-contact", !trip.contact());
      check("arrives", trip.arrived);
  }
  ```

  Use the supplied stream, not wall time. Changing the order of draws changes old reproducers.
- **Style:** run `cargo fmt` and `cargo clippy --all-targets` in the crate you edited. Each has a `rustfmt.toml` with the same settings.
- **The planner itself:** always call the real one, never a second implementation. The [simulator notes](self-driving-sim.md) explain the two kinds of worlds and their limits.
