# Offline test timings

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
