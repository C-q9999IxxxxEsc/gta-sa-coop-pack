# Self-driving replay clips

From the repository root, unpack a clip into a new directory and replay it:

```powershell
python -m tools.gameplay_tests.ride_clip load modpack/tests/ride_clips/hill.zip build/hill
python -m tools.gameplay_tests.ride_trajectories build/hill --frame 0
python -m tools.gameplay_tests.ride_sim build/hill --modes reactive
```

Times are seconds from the first source observation. Each clip starts at frame 0
with no previous plan. The simulator defaults to full steering. Add `--steering-cut`
to reproduce the reduced player steering in version 10 rides.

| Clip | Recording | Seconds | Encounter |
|---|---|---:|---|
| `hill` | v10 | 43.4–46 | Downhill approach to oncoming car #14609 |
| `rear` | v10 | 79.5–84 | Rear-end collision with #15623 |
| `slope` | v10 | 91–95 | Passing #11012 on a slope |
| `clip` | v10 | 28–32 | Contact with nearly stopped #6920 |
| `stuck` | v10 | 84–95 | Blocked by #15623 after contact |
| `uturn` | v10 | 0–6 | Unfinished U-turn |
| `wrong` | v10 | 0–3.8 | Driving away from the route |
| `new` | v11 | 13–18 | Full-steering replay |
| `bridge1` | World capture | 36–40 | #4868 overhead |
| `bridge2` | World capture | 2.3–4.7 | #6658 overhead |

The other clips, and `wrong`, belong to `test_ride_encounters.py`, which lists each incident with its time
in the recording. Names starting with `old-` are v10 rides, the rest v11. They are compressed with LZMA,
which makes them about a third of the size that `ride_clip cut` writes.

Clips near the bridge support at (-1830, -40) carry the heights of scenery above the ground,
added with `python -m tools.gameplay_tests.ride_ground <clip> --instance <instance>`.

The bridge captures include unfiltered traffic and have no command timeline.
The ride clips retain commands between replans and omit recorded candidate paths.
