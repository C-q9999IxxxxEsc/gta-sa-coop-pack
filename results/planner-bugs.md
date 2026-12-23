# Planner bugs found with generated worlds

Failures in seeds 0-399 of each case in `modpack/tests/SelfDrivingProperties.h`, in the simulator. Nothing here was
driven in the game. *Before* is the planner of `c88b010`, *after* is `da1e7cd` on `fix/self-driving-planner-bugs`.
Both ran the same tests.

| Case | Before | After | Cause | Fix |
| --- | ---: | ---: | --- | --- |
| `hill-scenery` | 94 | 0 | A long path was a straight line in height, the kept tail of the last plan ran on level, and heights were lost more than 12.6 m from the centre line | Paths and kept plans take the height of the road, also in the third lane |
| `moving-scenery` | 200 | 0 | Objects faster than 0.25 m/s were skipped | They are obstacles that slide on and slow down |
| `crossing-traffic` | 28 | 0 | Car boxes were compared only every 0.1 s | Also at five moments in between, when the cars are close enough |
| `beside-the-route` | 104 | 0 | Right of the route, the lane weight lost to progress | THREAD uses a lane weight of at least 1 when 5 m or more off the lane |

- `moving-scenery` was stricter when the bugs were first reported (340 of 400). It now has slower and faster objects, and
  counts only contacts with the front of the car while the car is the faster one. The rest slid into the car.
- `crossing-traffic` is not perfect: seeds 642, 1165 and 1186 of 0-1499 still end in a graze of 11-17 cm. The planner
  sees them coming, but contact with traffic is a cost and not forbidden in the shipped settings.

## Boxed in: C24b or one more condition

`bug-boxed-in` is left to C24b on `feat/self-driving-manoeuvre` (`38d872a`). The alternative was one more condition in
`WatchJam`: push once reversing has been found blocked. Same 400 worlds, parked cars 10-130 cm in front and behind:

| | Before | One condition | C24b |
| --- | ---: | ---: | ---: |
| Gets out | 282 | 400 | 400 |
| Touches a parked car | 272 | 390 | 303 |
| Touches one, with 90 cm or more of room (133 worlds) | 123 | 123 | 36 |
| Median time to the goal | 14.0 s | 14.0 s | 19.8 s |

C24b is better: with room to shuffle it mostly leaves without contact. Below 90 cm both always push. The extra condition
is only faster, so it was dropped. The parked cars cannot move in this simulator, so it does not show how far they are pushed.

Merged with `fix/self-driving-planner-bugs`, C24b keeps all five cases at 0 of 400. The merge has one conflict, in
`ExtractStaticBoxes` in `trajectory_rollout.cpp`: the box needs both `PassHeight(part,top,stepM)` and `velocity`.
