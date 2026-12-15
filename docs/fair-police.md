# Fair Police — native co-op implementation spec

**Status:** The reference was decoded statically for classic GTA SA 1.0 US.
[Patrol restoration](troubleshooting.md#npcs-standing-still-after-a-scripted-task-10-us)
was verified in-game solo and with two local co-op clients.

When an NPC hurts a surviving pedestrian or player, a nearby officer on foot,
in a car or on a bike can intervene. The **victim's game observes the incident and nominates one officer.
Only the officer's game can give that officer a task.** Players are never suspects.
The feature neither awards nor removes wanted stars.

See [NPC ownership and the live bike regression](gameplay-test-architecture.md#2-who-controls-an-npc) for sequence and task diagrams.

## What Fair Police v1.2 actually does

Reference: Junior_Djjr (MixMods), `Fair Police/cleo/Fair Police (Junior_Djjr).cs`,
1,284 bytes, SHA-256 `31b1c15dc3d808946beded3094b9602612c1e6dd8888b7df49e7366130e27c06`.
The sibling readme supplies the version and credit. The `.cs` is compiled CLEO bytecode.
Decoded with [scm_disasm.py](../tools/re/scm_disasm.py) and the [Sanny Builder SA
library](https://github.com/sannybuilder/library/blob/master/sa/sa.json) v1.70:
184 instructions, no undecoded tail, all 45 branch/call targets on instruction boundaries.
Offsets in this table are **file offsets**, in hex.

| Range | Observed behavior |
|---|---|
| `000–01A` | A positive first argument runs the officer cleanup worker. Otherwise start the scanner. |
| `01B–0D0` | Cache player 0's ped. Every `WAIT 0`, only at zero wanted stars, scan occupied ped slots 0 through 109 inclusive. Construct handles from `(slot << 8) + poolByte`. |
| `0D1–11E` | Victim: highest-priority script event `080E` equals `9` (damage), ped type is not `6` (cop), health is positive. **The player is allowed here.** Fatal hits fail this test. |
| `11F–1EB` | Read the victim's last damage entity. Require a ped, positive handle, not player 0, alive, type `>= 4` and `!= 6`. A vehicle source is rejected; the script never looks up its driver. |
| `1EC–223`, `4B3–503` | Classify the aggressor's **currently selected** game weapon (`0470`) using standard-skill info. Fire type `1` (instant hit) or `2` (projectile) selects the long-range branch. Everything else selects the short one. This is not a test of what caused the damage. |
| `2B2–435` | Second pool scan. Find the nearest living type-6 ped to the **aggressor**, using 3D distance. Eligibility is `distance < radius OR 09ED(cop, aggressor)` (spotted in front). Radius is 200 or 50 game units respectively. Best starts at `9999.9`; strict improvement preserves the first slot on ties. |
| `224–283` | **After** selection, require `062E(cop, 1506) == 7`. If busy, return without trying the second-nearest cop. Request/load/give/release: long branch model `346`, game item `22`, quantity `100`; short branch model `334`, item `3`, quantity `1`. |
| `284–2B1` | Issue `05E2 TASK_KILL_CHAR_ON_FOOT(cop, aggressor)` and start another copy of this script with the officer handle. No arrest, vehicle chase, new police spawn or wanted-level write. |
| `436–4B2` | Worker polls once per frame. Exit if officer disappears/dies. When `062E` returns `7`, immediately clear **all** that officer's tasks (`0792`) and exit. It does not check wanted level again or restore equipment. |

`0485` and `059A` serve as true/false on this build. The two `IF 21` blocks are
two-way **ORs**. A wall or facing away does not disqualify an officer inside the
radius. The script has no mission, interior, vehicle, cooldown or per-suspect guard.
Each qualifying victim can run the selection again on every scan.

### Executable checks

Checked the following against a managed `gta_sa.exe` matching the [pack's 1.0 US
SHA-256](../README.md#requirements). Addresses here are **virtual addresses**.

| Evidence | Implication for the port |
|---|---|
| `0x473679` (`080E`) resolves through `0xB74490`, reads `CPed + 0x47C` then byte `CPedIntelligence + 0xD1`. `0x602050` records a script event by priority. The reset at `0x46A261–0x46A272` checks `CreatedBy == 2`. | This is a sampled event, not a unique hit notification. Don't assume an ambient ped's value resets every frame. |
| `0x4B5C7E–0x4B5C98` stores a non-null damage source at `CPed + 0x764` and game time at `+0x768`; `0x48D04C` compares the source. `0x5E1738–0x5E1745` tests `(entity[0x36] & 7) == 3`. | Use the timestamp for freshness. The CLEO code advances its pointer by `0x36` and passes that interior address to `0AEA`. `0x54FF60` derives a slot by division; native code must validate and retain the **base** pointer. |
| `0x404910`, `0x54FF60`, `0x54FF90`, `0x46A233–0x46A25D` show the byte map at pool `+4`, size at `+8`, stride `0x7C4` and handle generation byte. | Use the live pool size and [Game.cpp](../src/client/shared/game/Game.cpp) validation helpers. Check slot bounds before resolving a saved handle. |
| `0x743C60` selects the standard info record for skill `1`; the script reads its first dword. `0x47B26F` (`09ED`) calls `0x5E1660` with flag **0**; that path also checks horizontal distance against `40.0` (`0x858A10`). | Preserve the actual opcode. On level ground, the visibility alternative adds little to a 50/200 radius. Don't turn it into a mandatory sight test or unlimited visual range. |
| `0x49220A` (`062E`) queries `0x608710` and maps no record (`-1`) to `7`. `0x490F46` (`05E2`) constructs a task via `0x620E30`, target at `+0x10`, type `1000` via `0x620EE0`. | `1506` is decimal `0x05E2`, the **script command**. `1000` is the **native task type**. `7` means finished/absent, not proof the officer is otherwise idle. |

## Build and integration

Ship an optional C++ `FairPolice.asi` in `modpack/mods/fair-police/`, following
[Ped Robbery](../modpack/mods/ped-robbery/mod.json) for discovery and
[Pigeons](../modpack/mods/pigeons/dllmain.cpp) for mod packet registration.
Credit Junior_Djjr in `modpack/CREDITS.md`. No CLEO, Mod Loader or original script
in the payload. Test with the old script absent to avoid two dispatchers.

- `mod.json`: id `fair-police`, build target `fair_police`, category `gameplay`, optional, initially
  off, `release: true`, `build.hotReload: true`. Install under `scripts/`, preserve
  `FairPolice.ini` (`Enabled=1`, `Debug=0`). Keep the two radii fixed for v1.
- `dllmain.cpp`: bind the versioned co-op API lazily, support standalone and
  DevHotReload lifetimes, register/unregister callbacks, no HUD or input hook.
  Run one game-thread tick per frame. Use a single callback path in either mode.
- `dispatch.cpp`: event sampling, candidate ranking, reservations and cleanup.
  `coop_sync.cpp`: encode, validate and queue nominations. Keep the decision
  functions independent of raw game memory so they can be tested with snapshots.

### Required client support

`CoopGetPedOwnership` alone is insufficient. In [Peds.cpp](../src/client/entities/ped/Peds.cpp),
`OwnershipOf` returns `0` for both offline and untracked/not-ready, and `3` for
players **and** non-transferable mirrors. `SpawnMirror` deliberately creates remote
cops as civilians. `NetPed::pedType` preserves their real role. A local type check
would miss a remote officer and could mistake that officer for a suspect.

Add a small **proposed** `CoopGetAmbientPedApiV1` export to `coop.asi`, with a
size/version checked C table shared with the ASI. Keep `NetPed`, STL objects and
game pointers inside the client. Provide these operations on the game thread:

1. **Frame:** ready/restarting, session/world generation, local peer ID, mission
   or cutscene active, save/prologue flags, local game time, `NowMs()` and live
   players' area, position, wanted level and state age. Invalidate the generation
   on load, disconnect and resync.
2. **Enumerate/resolve:** copy occupied ped snapshots by validated local handle
   or `(owner, netId)`; include player identity, authoritative type, ambient
   eligibility, life/vehicle state, effective area, position, current class,
   event, source handle, damage time and mirror state time/age. Resolve players
   through `FindPlayerPed` and `Players::FindByPed` first. Use `Peds::Find`,
   `HandleOf`, `FindOwned`, `OwnerOf` and `AreaOf` for NPCs. Never resolve a
   damage pointer as a ped before `IsPedValid` and the entity-type check. Use
   `state.weapon` for mirrors: `ApplyMirror` can delay visual changes by a second.
3. **Query/act:** narrow wrappers for spotting, script status, current task/target
   and owner-only assignment. Revalidate identities at the point of mutation.
   Reuse [script::Cmd](../src/client/shared/game/Script.h), `WeaponInTable`,
   streaming helpers and `FindTask`/`TaskPending` in `Peds.cpp`. `Cmd::Run()` is a
   condition result, not an assignment acknowledgement. No generic remote opcode
   execution. Missing/incompatible API: log once and stay inactive.

For mirrored NPCs, creator flags on the local copy describe the **mirror**.
Reserve `PedSyncState::extra` bit `0x02` as `X_AMBIENT` beside `X_WAVE`. In
`Peds::Capture`, set it only for `PED_GAME` peds without script brains, special
models, mission types, player-group membership or attack-wave duties. Apply the
same predicate locally. Preserve `X_WAVE`; `WriteState`/`ReadState` already carry
the byte. Treat missing eligibility as false. This keeps the packet length and
server relay unchanged. Verify compatibility with a peer that ignores the bit.

Let [Ped Robbery](../modpack/mods/ped-robbery/interaction.cpp) temporarily mark
an officer unavailable via the same API while it controls that ped's decision
maker, hands-up task or ride. Key this exclusion by world and handle; refresh
while controlled and expire after 500 ms without renewal. Keep its witness and
wanted logic independent. A greeting alone is not a damage event.

## Dispatch algorithm

The co-op rules narrow the original to free-roam patrols and fresh incidents.

1. **Observe once.** Sample every gameplay frame, independently of the 50 ms
   `Peds::OnPostProcess` scan. Only observe the local player or a locally
   simulated ambient victim. Never sample other players or mirror victims.
   Require event `9`, positive health, not dying/dead and not a cop. Pair it
   with a valid source and a new `(victim handle, damage time, source handle)`.
   Use unsigned game-time age `<= 250 ms`. Consume the tuple even when blocked;
   never replay a hit when stars disappear. Seed the baseline on load/re-enable.
2. **Validate.** Reject self-hits, non-ped sources, either player's avatar,
   types `< 4`, cops, non-ambient or dead suspects. Read the suspect's selected
   class once. Skip unknown/invalid info. Require the same effective area for
   victim, suspect and officer. Suspend during loading, saves, prologue,
   missions and scripted scenes. A hit on a player is reported by that player's
   game, even if the aggressor belongs to another peer.
3. **Yield to wanted gameplay.** Require zero local stars at the observer and
   officer owner. On both, also veto a living wanted peer in the incident area
   within 200 units of the suspect. Ignore dead players and other interiors;
   suppress decisions when a relevant peer's state is missing or older than
   1 second. Use `RemotePlayer::state.wanted` and `stateRecvMs`. Never request
   cop ownership or interfere with `ScanOwned`/`QueueGiveAway` wanted handoffs.
4. **Nominate once.** Consider live ambient officers on foot and seated drivers
   and passengers of cars and bikes. Only drivers can stop a moving patrol, so
   passengers qualify when stopped. Skip entry, exit and seat changes. A seated
   mirror must match the synced vehicle and seat. Rank visible-to-the-client
   entities, including streamed mirrors, by the original predicate below. No
   artificial police spawns beyond the stream boundary. The victim owner alone
   breaks ties; other peers never repeat the election.

   ```text
   radius = 200 if class in {1, 2} else 50
   best = none; bestDistance = 9999.9
   for cop in ascending local pool slot:
       d = distance3D(cop.position, suspect.position)
       if d < bestDistance and (d < radius or spottedInFront(cop, suspect)):
           best = cop; bestDistance = d
   if best exists: submit once to best.owner
   ```

5. **Commit on the officer owner.** Re-resolve the exact officer and suspect.
   Recheck readiness, area, wanted gate, ambient eligibility, range/spotting and
   class. Require script status `7`, no reservation, no conflicting primary
   combat, arrest, pursuit or scripted task. A rejection ends this incident.
   Reserve before streaming; coalesce repeat hits on the same suspect for
   1 second. Allow at most one pending/active assignment per cop and per suspect
   on this owner. Reject pending script events and temporary exclusions too.
   Simultaneous distinct incidents on different owners may enlist different
   officers; there is no global lock.
6. **Assign once.** Reuse loaded models or request asynchronously, with a 500 ms
   deadline. Revalidate before issuing the reference item grant and `05E2` once.
   Release only this request's streaming claim on success, cancellation or
   timeout. No synchronous `LOAD_ALL_MODELS_NOW` in a crowd. Check for the
   matching native task/target over the next 500 ms; never loop the grant.
   For seated officers, `05E2` checks the vehicle and in-vehicle flag at
   `0x62B53E` and starts a leave-car subtask (`704`, constructed at `0x625FCC`).
   Track the same assignment through the exit, including GTA's timed retry if
   still seated (`0x62B2CD`). Ped sync already replicates `F_LEAVING`.
   If still queued, keep the cop unavailable until the script record clears.
7. **Retire safely.** Track world generation, both handles and network identities,
   task instance and target. On completion, replacement, death, despawn or
   handoff, retire the assignment. `05E2` can replace a patrol in primary slot 3,
   leaving only stand-still (`203`) in default slot 4. After a confirmed response
   ends, the owner can put a fresh native patrol (`0x673D00`, `0x681AF0`) in
   slot 3 if it is empty or still holds that response, the same stand-still
   remains, and no other script has taken over. Temporary responses in slots
   0–2 (such as stepping around another pedestrian) finish first.
   Drivers and riders normally have drive-wander (`711`) above simple drive
   (`709`); passengers may have only `709`. GTA changes the default to wander
   (`912`) on exit. Keep that default. If the intervention is still leaving
   the vehicle, respect its native abort result (`0x625E40`) before removal.
   If cancellation has to wait for the exit, recheck ownership and the exact
   task before removing it.
   On wanted/mission takeover or disable, cancel
   pending work; relinquish only a positively identified task still owned by
   this feature. If identity is uncertain, let GTA manage it. Never replay the
   original blanket `0792`, alter a mirror, restore stale inventory or clear a
   successor task. Clear queues/reservations on shutdown and hot reload.

Offline or entirely local incidents take the same decision path without packets.
An unannounced local ped can participate locally; a cross-owner nomination needs
network identities for all NPCs. Allow up to 100 ms for normal announcement,
then drop if still unresolved. Never turn a missing mirror into a local spawn.

## Cross-owner nomination

Use the existing [Session.cpp](../src/client/shared/api/net-session/Session.cpp)
`CoopSetModPacketCallback` / `CoopSendModPacket` with `G_MOD_DATA`, tag `FPOL`
(`0x4C4F5046` little-endian), channel `0` (reliable). The [server](../src/server/app/server/Server.cpp)
adds the sender and broadcasts to other peers. Only the addressed cop owner acts.
The local path calls the same validator directly.

**v1 payload**, 18 bytes, explicitly little-endian, no struct padding:

```text
u8 version=1, u8 copOwner, u32 sequence,
u16 victimNetId, u16 suspectNetId, u16 copNetId,
u32 observedCopStateTime, u8 suspectOwner, u8 longRange
```

- `victimNetId == 0` means the sending player; otherwise `OwnerOf(victim)`
  must equal the callback sender. Verify the player is present and alive or
  the NPC is a live ambient non-cop. Validate the suspect owner and the cop
  with `FindOwned`. Reject bad lengths, versions, flags, stale/unspawned
  entities, mismatched owners and player suspects. Queue copied values only;
  drain on the game thread. Bound to 32 entries and 8 nominations/s per sender.
- Echo the nominated mirror's `PedSyncState::time`. The cop owner compares it
  against **its own** low 32 bits of `NowMs()` with unsigned subtraction;
  reject ages over 1 second. This bounds delayed reliable deliveries without
  comparing two PCs' clocks. Deduplicate `(sender, sequence)` for 5 seconds;
  flush on peer leave/resync. Never send a pointer or local script handle.
- One nomination, no retry, fallback officer or second AI task on a mirror.
  If the cop owner has the feature disabled, the request expires harmlessly.
  `Peds::Capture`/`ApplyMirror` already carry movement, item, animation and
  aim (`aimKind == 2` for ped IDs). [Damage.cpp](../src/client/features/damage/Damage.cpp)
  already routes `TARGET_PED_BY_PED` to the victim owner. Do not send extra
  damage, rewards, wanted changes or a second animation stream.

## Acceptance checks

Build with `python tools/build.py`; confirm discovery via `python tools/modpack.py mods`.
With GTA and the server closed, run `python -m unittest discover -s modpack/tests`.
Use managed instances for the following checks, solo first and then with host and
guest roles swapped. With `Debug=1`, log one line per decision with sequence,
victim/suspect/cop identities and owners, branch, distance, status and outcome.

| Scenario | Pass condition |
|---|---|
| NPC hits CJ, then another civilian | Both surviving victims qualify. A fatal hit, cop victim, player/cop aggressor, vehicle source or stale timestamp produces no dispatch. |
| Mock `09ED=false` at `49.9/50` and `199.9/200`; mock it true beyond the radius | Only the lower values pass by distance; a true spotting result also passes. Near but obstructed works. Measure from suspect, including Z. |
| Equal-distance cops; nearest busy; repeated event for 60 frames | First slot wins a tie. Busy winner blocks fallback. One damage timestamp produces at most one nomination and grant. |
| Patrolling officer finishes an intervention; suspect dies before or during script record cleanup | The officer resumes walking on both clients. An unrelated successor task or an officer handed to another peer is left alone. |
| Host owns victim, guest owns cop; swap suspect ownership and repeat with player victim | Exactly one owner issues `05E2`. Remote cop is never a suspect. Both games show the response; health changes once per real hit. |
| One star on nearby partner, two-star handoff, distant partner in another interior | Nearby wanted play takes precedence, stock handoff still works, unrelated interior does not veto. Neither player's stars change because of dispatch. |
| Car driver, stopped passenger and bike rider nearer than a foot patrol | The nearest officer exits or dismounts via GTA, responds once and resumes patrol. No reassignment during the exit. A moving car uses the driver. |
| Ped Robbery interaction, recruit, mission, cutscene, vehicle entry/exit, pursuit, missing model | Protected tasks survive. No forced exit, blocking model load or delayed assignment after cancellation. |
| Queue duplicate/stale packet, reuse pool slot, hand off cop, disconnect, reload save/config or disable on one peer | No task on a replacement, no duplicate damage, stale callback or stuck reservation. Existing ped sync stays readable with the new bit. |

Before enabling by default, trace `080E`, source and timestamp on both sides of
`CGame::Process` for local and relayed hits. Confirm the chosen tick sees all three
together, including a player victim. If post-process misses a short-lived event,
capture the tuple at the pre-process boundary and deduplicate across both samples.
