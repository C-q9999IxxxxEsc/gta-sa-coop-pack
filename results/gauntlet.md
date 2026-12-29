# Planner failures in harder worlds

`python tools/test.py --survey gauntlet --trials 3000`, seeds 0-2999, simulator only. Nothing here was driven in the game. See [harder worlds](../docs/blood-testing.md#harder-worlds) for what counts as a failure.

154 of 3000 worlds failed (5.1%). Another 54 were left out because the reference driver failed too, and 25 because another car ran into ours while it stood still.

| Level | Failed |
| --- | ---: |
| 1 | 7 of 568 (1.2%) |
| 2 | 17 of 572 (3.0%) |
| 3 | 20 of 642 (3.1%) |
| 4 | 42 of 587 (7.2%) |
| 5 | 68 of 631 (10.8%) |

| Failure | Worlds |
| --- | ---: |
| Hits the car ahead, which brakes at 4.8-8 m/s² for 5 s | 67 |
| Contact with cross traffic | 52 |
| Not at the goal after 60 s | 34 |
| Hits scenery | 1 |

With a car ahead 7.0% of the worlds failed, without one 3.1%. With cross traffic 7.0%, without it 3.3%. Hurry mode made no difference (4.98% against 5.28%).

The causes have not been looked into. Cross traffic never brakes for our car, which real GTA traffic often does, so those contacts are the least certain.
