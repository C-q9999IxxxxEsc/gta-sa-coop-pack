# Random Events: PR #19 test plan

**Decision: keep [#19](https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack/pull/19) in draft.** First make the tests detect a stationary NPC and an incorrect payout. Then reproduce the race and animation reports, cover all eight encounters, and verify replication on two clients and two PCs.

Reviewed [PR head `6e0ca4d`](https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack/tree/6e0ca4d51ea028d6a21086656503ca2a6ec31f49) against gameplay framework `81f01d5`. Commands below assume a checkout of the PR. Sections 1–4 describe **proposed coverage**.

## Baseline and commands available now

| Checked on the PR head | Result |
|---|---|
| `python tools/test.py --list` | Two Random Events cases: `thief-return` and `hitchhiker-ride`. |
| `python tools/test.py --native random-events` | Passed. Covers configuration, scheduler, rewards, ownership helpers, packet codec and texts. Neither `events.cpp` nor `world.cpp` runs here. |
| Synthetic evidence through `registry.check` | **False PASS in both cases.** Only final-step entry, completion and reset rows; valid-looking spawn and Helped logs; `$1` wallet delta against `$200` thief / `$150` ride reward. No movement or seat evidence. |
| Live GTA, paired and two-PC runs | Pending. The author reports missing animations and broken races. The suite has no `verify_pair`, generated cases, mutations or replay adapter yet. |

Use the [Windows setup](gameplay-testing-roadmap.md#run-the-live-regression-milestone-1), a managed classic 1.0 US instance and a free-roam save. Supply `--instance PATH --save PATH` if needed. The runner writes `Enabled=1` and `Debug=1` in its disposable profile. Start cold:

```powershell
python tools/test.py random-events/thief-return --game
python tools/test.py random-events/hitchhiker-ride --game
python tools/test.py --diagnose build/test-runs/RUN_ID
```

Keep both run IDs as the pre-fix baseline. These cases force the event, inject input and teleport the player. They skip scheduling, physical controls and most travel. For manual tests enable the mod in a separate managed instance, set `Debug=1` in `scripts/RandomEvents.ini` and select one event at a time.

## 1. P0 — Make a pass trustworthy

Extend `RandomEventsFixture` and `random_events.py` using the [scenario lifecycle](gameplay-test-architecture.md#adding-a-case) and [temporal assertions](../tools/gameplay_tests/temporal.py).

1. **Arrange.** Require a clean baseline, known wallet, player state, world, streamed ground and a known event variant. Record the initial `finished` count; require exactly one increment. `Force` can finish a previous event. Reject contamination before forcing. Record actual heading, models, destination and random branch; the network seed does not seed the mod.
2. **Trace.** Record request and consumption separately, event ID/type/variant, phase, game time and entity identities. Sample native positions, all five primary task slots, child/target, animation name and progress, seat/driver, blips, wallet and wanted level. Extend the test API where needed. Use game time for durations and wall time for deadlines. Mark warps and exclude them from movement.
3. **Observe.** Match one spawn, activation, choice where applicable and ending to the same event. Check sprite **37**, coordinate type **4**, removal on activation and no mission start. Verify the animation actually advances on the intended ped. Trace loading, assignment, interruption and completion; distinguish an absent request from a failed load or immediate task replacement. Retain a short video for visual checks the probe cannot measure.
4. **Settle and release.** Match the exact payment to the log, result and independently sampled wallet, including fees or losses. Check for a second payment after completion. Before fixture cleanup, verify prompts and event blips clear and surviving visible NPCs resume appropriate behavior. For an unobstructed walker, propose ≥1.5 m displacement over ≥800 ms of uninterrupted ambient walking; restart on interruption. Recompute from coordinates. A missing handle or `CreatedBy == 1` alone cannot establish [recovery](troubleshooting.md#npcs-standing-still-after-a-scripted-task-10-us).
5. **Reset.** Check success, failure and cancellation. Restore money, position, density and fixture entities; verify no stale event, passenger, callback or prompt on the next run. Discard a changed world without touching old handles. `Scenario::FreeRoam` rejects wanted, mission and save transitions; test those manually in cold sessions until a case-specific guard and reset exist.

**Test the verifier first.** In `modpack/tests/test_random_events_evidence.py`, pass one complete trace per case through `registry.check`, then change one fact at a time:

| Change to a passing run | Required result |
|---|---|
| Remove a required sample, mix run IDs, omit reset or use an unrelated log | `SETUP_ERROR`, identify missing or invalid evidence. |
| Freeze coordinates while retaining reported distance, freeze the clip, or keep the passenger seated through payment | `FAIL` at the first violated movement, animation or exit check. |
| Credit `$1` instead of the recorded reward, pay twice, or finish the wrong branch | `FAIL` with expected and observed values at the offending tick. |

Preserve an earlier gameplay failure if later evidence is absent. Use `--asi PATH` to compare isolated faulty and fixed plugins against the same probe and save. A timeout or build error does not demonstrate detection.

## 2. P0/P1 — Solo gameplay matrix

Run the first three rows first. Add one live case per missing event under `tools/gameplay_tests/probe/cases/random-events/`. Check the alternate paths with deterministic variants or recorded manual runs. Amounts assume `RewardMultiplier=1` and a wallet away from its limits.

| Event | Required observation | Alternate or failure path |
|---|---|---|
| Thief | Observe a real flee **before** moving the player near the thief. Catch on foot, switch target blip to victim, return once for `$200–300`; both NPCs recover. | Escape pays zero. Explicit keep pays `$300–500` and adds one star. Check victim loss separately. |
| Hitchhiker | Visible waiting pose, stop and honk, same passenger boards, destination appears, stop at destination, passenger exits, then `$150–225`. | Full car, abandonment, robbery and trap. Block exit past 6 s: a timeout must not prove exit. |
| Street race | See race sequence below. Require both a player win (`$500–750`) and a genuine opponent win (`$0`). | Decline, leave vehicle, stray too far, stall or lose opponent. |
| Broken car | At `$50`, debit once, health `300 → 1000`, original driver boards and drives away. Net change = `$120–180` reward minus `$50`. | `$49` cannot buy repair. Decline or take car: no repair debit or cash reward. Block boarding beyond 15 s. |
| Street fight | Wait for reciprocal reactions before choosing. Break up, observe separation and `$80–120`. | Take a side: verify target switch and pay only on the correct resolution. Walk away for zero. |
| Gang tax | Observe victim surrender, reaction to intervention, victim escape and `$160–240` only after resolution. | Take cut: `$240–400`; record the conditional wanted change. Timeout pays zero. |
| Drunk | Stagger while moving, approach, board, ride, exit and pay `$90–135`. | Sick variant after 20 s, refusal branches, no seat and abandonment. |
| Thrown keys | Observe approach, visible throw, green marker and departure. Only driving the marked car resolves the offer. | Clean/broken: no cash; goods: `$250–700`; stolen: two stars, no cash. A line of dialogue is insufficient evidence of a throw. |

**Race reproduction.** The PR implements one finish coordinate. Start on a clear road with the opponent seated. Accept within 18 m; record a reachable road target 260–340 m from the player, one finish marker, `3 → 2 → 1 → GO` over 3 game seconds, then the drive request. Hold the player still and measure the opponent's actual displacement, route progress and first entry within 14 m. Repeat with the player driving first. Record the first divergence: prompt, target, countdown, driver, progress, crossing, payment or cleanup. Verify no early win, repeat finish or lingering marker.

Check exactly at and just beyond **10 s** continuously out of a car, **600 m from the finish** and **180 s** racing. Use a longer `--timeout` for real-time expiry. Characterize two ambiguous wins before sign-off: losing the opponent during `Racing` currently returns `Helped`, and simultaneous arrivals check the player first. Agree on outcomes before encoding them as passing behavior.

**Unforced run.** Check first delay, 90–240 s interval, 600 s type cooldown, enabled mask, vehicle eligibility, off-camera 75–150 m placement and the visible keys exception at 25–60 m. Exercise `QuestionBlip=0` (the current spawn log is conditional), wanted suppression, pause, mission/save, interior, death, reload and disable mid-event. Separate waiting expiry (>320 m or >4 min) from active expiry (>220 m for non-following events or >10 min), allowing earlier event-specific exits.

## 3. P0 — Ownership, replication and payouts

Add `Paired()` plans and `verify_pair` using the [paired fixture](gameplay-test-architecture.md#paired-live-fixture). Assign **owner** to the event runner and **observer** to the partner. Use barriers only for readiness; send `RNDE` and entities through the real session. Arm before START for announcement tests or after both mirrors resolve for END tests.

| Trial | Pass condition |
|---|---|
| Same candidate, unequal distances, then exact tie | Feed a fixed candidate through `TrySchedule` **before** ownership checks. `Force` bypasses them. Nearest wins, lower peer ID breaks ties. Check suppression just below 250 m and eligibility at 250 m. Concurrent nearby STARTs must converge to one event. |
| Thief and broken car, swap host/guest | Correlate `(sender, event ID)` and `(owner, net ID)` per ownership interval. Both games see the same actors, car, movement and occupants. No duplicate director or second choice. Compare visible results, never local handles or absolute clocks. |
| Reward at 59.9, 60 and 60.1 m | Measure XY distance to the **END anchor at receipt**, including a moved event. Owner gets full reward once; partner gets floor half at ≤60 m (`301 → 150`), otherwise zero. Repeat with sharing off, zero reward and a duplicate or unmatched END. `Receive` currently pays without requiring a matching live START. |
| Cross paths, disconnect and rejoin | Trace event authority separately from entity ownership. No duplicate spawn, stale suppression or double payment. `OthersCloser` runs at scheduling; no explicit mid-event transfer is evident. Verify peer departure clears the record before the 15-minute expiry; `PeerLeft` has no director call site on this head. |
| `CoopShareScriptEntities` scope | Create external-script ped/car controls before, inside nested scopes, after inner close and after outer close. Only in-scope entities replicate. Repeat after failed creation and extra close. Check another mod's helpers stay local and normal story entities still sync with Random Events off and on. |

**After paired support lands**, run cold with both role assignments. Set direction explicitly for owner-to-partner traffic:

```powershell
python tools/test.py random-events/thief-return --coop --observer guest
python tools/test.py random-events/thief-return --coop --observer host
python tools/test.py random-events/thief-return --coop --observer guest --network delay --direction to-guest
python tools/test.py random-events/thief-return --coop --observer host --network cut --direction from-guest --seed 3
```

Repeat with jitter, loss and reorder (seed 42). Check `packets.jsonl` against the requested profile, direction and activation window; require actual overtaking for reorder. Treat unproven impairment as inconclusive per the [framework review](gameplay-test-review.md). After recovery require matching final state and at-most-once payouts. Repeat direct thief, car, race and disconnect cases on **two PCs**, switching host. Capture both views, real horn/key input, English/Polish prompts and cleanup.

## 4. Regression and merge checklist

- [ ] Convert the native executable to [named cases and generated checks](gameplay-test-architecture.md#adding-a-generated-check). Generate clock wrap, cooldown edges, distance ties, odd payouts and duplicate packet sequences. Require mutations such as `< 60` instead of `<= 60` and reversed tie-break to fail the intended assertion with a repeatable seed.
- [ ] For reproducible decision bugs, isolate the decision code from GTA, then add a [capture and replay adapter](gameplay-test-architecture.md#from-a-live-incident-to-offline-replay). Record clocks, random inputs, positions, choices and incoming packets. Validate identity and completeness, reproduce on old code, shrink and save a passing regression on fixed code. Replay cannot certify animation or replication.
- [ ] All eight primary paths and listed failure branches have evidence. Repeat the three highest-risk solo paths ten times each with `--game --repeat 10`; confirm fresh generations, clean resets and zero unexplained failures. Resolve race and ownership ambiguities with the maintainer.
- [ ] Direct, impaired and two-PC checks pass. Recheck `ambient/civilian-snapshot --game` and `fair-police/bike-response --coop` through `python tools/test.py` for shared-client regressions. Confirm the mod is off by default and disabling it removes the ASI.
- [ ] Run `python tools/test.py --close`, close GTA and the server, relink with `python tools/build.py client`, then run `python tools/test.py --native` and the [release checks](../modpack/TESTING.md#automated). Record any packaging checksum failure against the same base separately.

For each trial attach the commit, case/variant, settings, roles, run ID, verdict and first expected/observed difference. Keep `summary.json`, `timeline.jsonl`, `result.json`, `RandomEvents.log`, `coop.log` and any video or screenshot under the run ID; include `owner/`, `observer/` and relay metadata for impaired pairs. Keep saves and game assets out of git.
