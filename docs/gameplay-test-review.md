# Test review and targeted rewrite spec

**Scope:** `origin/main` at `cb8069c` (Widescreen Fix, launcher, Discord Presence) plus the gameplay evidence work on `feat/gameplay-evidence`. **Status:** proposed changes. The merge registers both incoming native suites; the failed controls below remain work to do.

The original eight native suites passed. The optional Widescreen check also verified 134 sites against a managed 1.0 US executable. Those checks do not establish that the tests catch the faults below. Each negative control used a copy of a passing run or an isolated build under `build/gameplay-tests/`. No modified executable or live run directory is needed as a permanent fixture.

## P1 — Verify the requested network fault

**Reproduction:** [network.verify](../tools/gameplay_tests/network.py#L34) accepted a seed-42 `cut` packet log when its report was changed to `profile="delay", parameters={"delay_ms":150}`. It also accepted moving activation to `0` in the same cut run. A nonzero delay or a drop counts as an impairment regardless of which profile was requested. [NetworkTests](../modpack/tests/test_gameplay_pair.py#L131) checks the generator and one real cut, but does not check this mismatch.

**Change:** keep the loopback relay. Replace the audit's “some impairment” test with a comparison against the requested profile, direction and seed, recorded before forwarding starts.

- Persist a versioned activation boundary in the relay's clock with enough precision to decide the first eligible packet and the end of a cut. Match it to the fixture's arm acknowledgement. Keep logs metadata-only.
- In receive order (`packet`, not JSONL line order), check unique consecutive IDs and monotonic receive times. Independently reconstruct the expected delay/drop for each eligible packet, consuming no draws during setup or for the clean direction. Pin short known-answer sequences for each randomized profile so a bug shared with the generator fails a test.
- In send order, require a consistent terminal state per packet: dropped, pending at shutdown, or sent at/after its due time. Only count actual overtakes in the impaired direction for `reorder`. A queue of unsent packets alone does not demonstrate delivery under delay. Report the first bad packet, direction, expected action and observed action as `SETUP_ERROR`, before evaluating gameplay.

**Acceptance:** compact fixtures for all five profiles in both directions. Reject relabeling, a shifted boundary that changes eligibility, altered parameters, an incorrect seeded decision, early send, dropped-and-sent, duplicate ID and reorder with no overtaking. Test a cut just before and exactly at 1000 ms, and a jitter log with sends out of receive order. Retain the real socket test. Mark older logs without sufficient evidence as unverifiable.

## P1 — Require usable evidence for a successful live run

**Reproduction:** in a passing paired run, replace the owner `dispatch.fpf` bytes between the 64-byte header and the 4-byte checksum with zeros and recompute `capture.checksum`. [pair.verify](../tools/gameplay_tests/pair.py#L72) still returned `PASS`; native replay exited 2. [Fair Police](../tools/gameplay_tests/fair_police.py#L12) checks only the envelope, identity and a minimum payload length. The [solo test fixture](../modpack/tests/test_gameplay_evidence.py#L41) even uses a zero-filled payload as positive evidence. In both solo Fair Police and Gasoline, setting the truncation flag and recomputing the checksum also left a live `PASS` while replay rejected the recording.

**Change:** give each replay adapter a validation-only mode that reuses its native reader, without running the current decision code. Validate bounded decoding, exact end of input, frame continuity, world, role and trigger. Return decoded identity and trigger metadata for comparison with the timeline. For paired receipts include sender, sequence, entities and observed time. Keep compatibility with `FPFLT001` receipts on `Normal` ticks and the newer `Receipt` marker.

- Require valid, complete primary captures on successful replay-enabled scenarios. Reject malformed or truncated required evidence as `SETUP_ERROR` with the role, file and reason. Diagnostic snapshots may be partial. Keep an earlier gameplay failure visible if a downstream role never received its trigger; do not suggest replaying an untriggered capture.
- Split timeline-only tests from end-to-end evidence tests. Use valid small recordings with matching metadata for the latter. Keep the existing independent money, engine, task and log checks. Valid framing does not prove a correct decision.

**Acceptance:** exercise the public verification path, not only the native reader. Test zeroed payload with valid checksum, truncation, trailing bytes, bad marker order, wrong role and mismatched receipt. Verify valid solo, paired fresh, paired stale and fuel evidence. A missed nomination must still report `nomination` first even without an owner receipt. A well-formed faulty decision must remain a gameplay `FAIL` (exit 1).

## P1 — Verify solo patrol movement from positions

**Reproduction:** in a passing solo bike timeline, copy the last `walk start` officer position to `all conditions satisfied`, leaving `walk_m=1.68677`. Verification still passed with zero displacement. Only [the paired owner](../tools/gameplay_tests/fair_police.py#L225) cross-checks the distance.

**Change:** move the position check into [verify_response](../tools/gameplay_tests/fair_police.py#L47). Bind both endpoints to the assigned officer. Use the last uninterrupted walk after retirement, finite XY coordinates, the existing 800 ms and 1.5 m thresholds, and 0.03 m tolerance for rounded coordinates. Keep the mirror's separate contract.

**Acceptance:** reject stationary coordinates with a positive distance, a substituted officer and a walk split by an interruption. Accept a restarted walk that meets the full thresholds from the new origin. Exercise both solo and paired paths.

## P1 — Make Discord IPC assertions deterministic and structural

**Reproduction:** [test_discord_presence.cpp](../modpack/tests/test_discord_presence.cpp#L83) passed after changing the activity field separator in `DiscordIpc.cpp` from `,` to `,,`. The fragments still matched invalid JSON. Separately, inserting a 500 ms pause just before the fake server sent `Ping` made the unmodified client test fail: the [350 ms sleep](../modpack/tests/test_discord_presence.cpp#L162) let the test disable the client first.

**Change:** retain private named pipes. Split serialization, handshake/activity, ping/clear and rejection into named cases. Parse the entire emitted UTF-8 payload with a JSON parser, checking types, nesting, values, nonce, escaping and explicit null on clear. A test-only transcript consumed by Python's `json` module is sufficient; require the check in the native runner too. Compare the actual pipe frames, not just the builder's return value.

Replace sleeps with bounded events for receipt of the matching pong and observation of rejection. Disable only after pong. Ensure timeouts cancel pending pipe operations, close handles and join workers, identifying the phase that timed out. Keep the outer runner timeout as a last resort.

**Acceptance:** the double-comma variant fails at JSON parsing. Delaying the server by 500 ms succeeds. Missing/wrong pong or missing clear fails at the relevant phase before the outer timeout. Repeat 20 times without a Discord Desktop dependency.

## P2 — Check the full HUD rollback

**Reproduction:** [the failure test](../modpack/tests/test_widescreen_fix.cpp#L302) fails write 70 and samples only the first X and Y entries. Skipping the second restore (`j == 2`) in [the rollback loop](../modpack/widescreen-fix/patcher.h#L606) still printed `ALL PASSED`.

**Change:** keep the existing fake memory, layout, configuration and optional executable checks. Save the complete byte map before applying the HUD changes. Inject one write failure at each forward write index, using fresh memory per trial. Require `WriteFailed` and exact map equality. For preflight mismatches and disabled settings, require zero writes as well as unchanged bytes.

**Acceptance:** the skipped-restore variant fails with the injected write index and first differing address. The original passes every index, including group boundaries and the last write. Keep `--verify-exe` opt-in and read-only.

## Delivery checks

Keep the registry, packaging, generated properties and saved replay regressions. Add the controls above alongside those tests. Run `python tools/test.py --native` and `python -m unittest discover -s modpack/tests` with GTA and the server closed. Recheck a direct pair, a cut with roles reversed and a solo patrol in disposable profiles. For each comparison, verify the original passes and the variant fails for the intended reason; a build error or process timeout is not detection.
