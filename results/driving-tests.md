# Offline driving checks

## Standalone SelfDriving + GPS (`defe24d`)

[Run the suite](../docs/driving-tests.md) with `python tools/test.py --driving`. The lab and replay simulator link the same Rust planner as the game. The ordinary generated checks cover 960 trials: 7 × 128 decisions, 24 journeys and 5 × 8 regression drives. The [harder worlds](gauntlet.md) run separately.

`python tools/test.py --mutations self-driving/shift-start --trials 128` changes the first rollout position by one metre in a build-only copy of the Rust planner. The lab detected `starts-at-the-car` at seed 0 and reproduced it in a fresh process. The unmodified lab passed.

## Known planner failures

Six previously failing seeds from the `c952fb9` baseline were checked again at the standalone import. This is a targeted comparison, not a resurvey of every seed.

| Case | Still fails | Now passes |
| --- | --- | --- |
| `crossing-traffic` | 319 (`no-contact`) | 137, 333, 464 |
| `moving-scenery` | — | 378 |
| `journey` | — | 468 |

Reproduce the remaining failure with `python tools/test.py --properties self-driving/crossing-traffic --seed 319 --trials 1`.

## Earlier simulator port

Before importing the standalone planner, the test lab and replay simulator were ported to Rust with the C++ driver held fixed. The following comparisons were recorded for that intermediate port, not for the current planner:

| Input | Compared | Differences |
| --- | --- | ---: |
| 13 generated checks, seeds 0–199 | Assertion, time, gap in millimetres and every other reported input | 0 |
| `gauntlet`, seeds 0–499 | The same | 0 |
| 35 recorded clips, raw and yielding traffic | Every field of all 22,606 steps, apart from computing time | 0 |

The original test timings and generator comparison are preserved in the history at `406a54c`.
