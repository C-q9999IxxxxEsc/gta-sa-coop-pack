# Offline test timings

## Port from Blood to Rust

The planner math, the generated drives and the replay simulator moved from Blood 0.0.26 to Rust 1.101. Both versions were built from the same C++ and compared:

| Input | Compared | Differences |
| --- | --- | ---: |
| 13 generated checks, seeds 0-199 | Assertion, time, gap in millimetres and every other reported input | 0 |
| `gauntlet`, seeds 0-499 | The same | 0 |
| 35 recorded clips, raw and yielding traffic | Every field of all 22,606 steps, apart from computing time | 0 |

The sections below were measured with Blood. Its commands, files and `--blood` option no longer exist.

## Move from C++ to Blood

Windows, i686 LLVM-MinGW, Blood 0.0.26. Baseline: `c952fb9`. These are wall times on one development machine, not a 100× claim. No GTA or live sessions were used.

| Work | Before | With Blood lab |
| --- | ---: | ---: |
| Build native self-driving suite, empty native cache, production Blood planner cached | 10.97 s | 10.00 s |
| Rebuild after a generated-test source edit | full rebuild | 1.40 s |
| Check unchanged native binary | 52 ms | 16 ms |
| Execute all 63 cases, including 960 seeded trials | 10.58 s | 6.02 s |

Builds timed `native.binary('self_driving', native.suites()['self_driving'])` with `perf_counter`. Empty-cache builds are single samples, not evidence of a stable cold-build speedup. Previously any change to `SelfDrivingProperties.h` recompiled the whole program. The new edit measurement is the median of three different comment edits to a temporary copy of `cases.blood`, including re-emitting Blood IR and linking. Unchanged timings exclude Python startup. Execution is the median of three alternating runs of each native executable, with stdout captured. `python tools/test.py --blood` also runs VM and simulator tests, so it is **not** the same workload.

The 13 generated checks keep the old counts: 7 × 128 one-decision trials, 24 journeys and 5 × 8 regression drives. For 40 seeds per driving check, all six old and new checks passed; elapsed time ranged from 2.22–7.22 s per check before and 0.99–2.27 s after. An offline comparison against the removed generator found no differences over mixed seeds 0–9999 in road positions, lane counts, ego and actor positions, headings and velocities, actor counts and sampled solid widths. This is not a proof of bitwise identity in every simulated drive.

The integration cases still exercise C++ APIs. The runner calls the real planner and physics for every trial, not a saved verdict. To verify the failure path, `python tools/test.py --mutations self-driving/shift-start --trials 24` shifts the first sample by one metre in a build-only copy. The expected result is `DETECTED`, `starts-at-the-car`, seed 0, confirmed in a fresh process.

## Tests run by `blood test`

Measured after the planner tests moved to Blood's own runner, on the same machine:

| Work | Time |
| --- | ---: |
| `blood check` of one package, unchanged | 0.04 s |
| `blood test --engine vm` of one package | 0.8-1.1 s |
| 13 planner tests × 8 seeds with `blood test --engine native` | 11.3 s |
| The same 104 worlds in the batch program (`--properties`) | 2.3 s |

`blood test` starts one 32-bit process per seed, because Blood cannot target i686. It is the slower way to run many seeds, so the default run uses it for one seed per test and the batch program for the other 960.

Both runners share the same test bodies. Compared with the original C++ tests built from `c952fb9`, they fail on the same worlds with the same assertion, time and gap in millimetres: seeds 0-1999 of the seven decision checks and 0-599 of the six drives.

### Known planner failures

These six worlds fail in the original C++ tests too. The default seeds do not include them.

| Case | Seeds |
| --- | --- |
| `crossing-traffic` | 137, 319, 333, 464 |
| `moving-scenery` | 378 |
| `journey` | 468 (does not arrive in 40 s) |

[planner-bugs.md](planner-bugs.md) lists no failures for the first two cases in seeds 0-399 at `da1e7cd`, so four of these appeared between that commit and `c952fb9`. The cause is not known.
