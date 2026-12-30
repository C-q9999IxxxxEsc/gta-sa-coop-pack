# Lively Peds (`LivelyPeds.asi`)

An optional gameplay mod: ambient passers-by shop, sweep streets, carry umbrellas in the rain and take brief, interruptible breaks during outdoor free roam. Each client schedules only for civilians it owns (at most one active break per owner), and existing co-op ped and prop replication shows the clip and can to other players (including players without this mod). The mod is opt-in (`defaultEnabled: false`), packaged as an optional component, and enabled via `--enable lively-peds` or the `full` profile.

**State:** on 2026-12-26 all eleven acts of `paired-drink` passed in the game (including `handed-over` via `RequestOwnership`, `goes-away`, `switched-off`, `dies`, `removed`, shots, and three models) with both the guest and the host owning the walkers; all eight acts of `paired-sip` passed with the can on the host and without the can in both directions. At the peak of the sip the can sits at eye height rather than the lips, and the first can appeared on the observer up to 0.34 s after the clip. Automatic owner selection, conservative safety checks, cooldowns, diagnostics, and optional packaging are implemented and verified both offline and in live two-client co-op GTA SA (`paired-roam` with guest observer and `paired-far` with host observer both passed on 2026-12-26). Walkers handed over off-screen more than 25 m away used to be deleted at once; `Peds::Adopt` now renews their 20 s grace timer (`CPed +0x54C`, [PedAdopt.h](../src/client/entities/ped/PedAdopt.h)).

In Ganton a walker sometimes flees before its sip: civilians dislike gang members (event 37, source model 105, 8 m away). The mod refuses such walkers (`reacting`) and requires candidates to remain calm across consecutive scans before starting.

## Configuration (`scripts/LivelyPeds.ini`)

| Section / Key | Default | Range / Meaning |
|---|---|---|
| `[General] Enabled` | `1` (file) / `0` (missing INI) | Master switch (`0` disables scheduling and cancels any active break under hot reload). |
| `[General] Auto` | `1` | `1` enables bounded owner-only automatic selection in outdoor free roam; `0` leaves only debug-export triggers. |
| `[General] Debug` | `0` | `1` enables debug probe exports (`LivelyPeds*V1`) for gameplay tests. |
| `[DrinkBreak] ScanIntervalMs` | `1000` | Cadence (ms) between idle owner scans (`250..30000`). |
| `[DrinkBreak] MinIntervalMs` | `15000` | Minimum wait (ms) after a break finishes before selecting another (`2000..300000`). |
| `[DrinkBreak] CalmMs` | `800` | Continuous calm duration (ms, across >= 2 scans) required before selection (`500..10000`). |
| `[DrinkBreak] StandMs` | `400` | Pause (ms) after stopping before raising the drink (`0..3000`). |
| `[DrinkBreak] PedCooldownSec` | `180` | Per-pedestrian cooldown in seconds (`10..3600`), keyed by `(handle, model)` and cleared on model/world change. |
| `[DrinkBreak] AreaCooldownSec` | `45` | Per-street-cell cooldown in seconds (`5..600`), applied only after a break acts, cleared on world change. |
| `[DrinkBreak] AreaCellM` | `35` | Grid cell size in metres for area cooldowns (`10..200`). |
| `[DrinkBreak] MinRangeM`, `MaxRangeM` | `4.0`, `38.0` | Distance band (m) from the local player (`MinRangeM`: `2.5..25`, `MaxRangeM`: `min+4..80`). |
| `[DrinkBreak] Clip` | `0` | `0` = `VEND_Drink2_P` (left arm, 3.33 s), `1` = `VEND_Drink_P` (both arms, 1.33 s), `2` = alternate. |
| `[Shopper] Enabled` | `1` | Moving bag/briefcase walker (`CJ_BS_BAG` 2663 / `briefcase` 1210 + `C_LIVELY_PEDS/lp_carry_bag`, curated LS/SF/LV commercial zones `08:00..21:00`). |
| `[StreetCleaner] Enabled` | `1` | Morning storefront cleaner (`CJ_MOP` 2712 + `C_LIVELY_PEDS/lp_sweep_loop`, curated LS/SF/LV spots `05:00..10:00`, `G_MOD_DATA` spot leases). |
| `[SnackBreak] Enabled` | `1` | Daytime burger break (`FOOD/EAT_Burger` + `CJ_BURG_2`, `07:00..22:00`) and evening bottle break (`GANGS/drnkbr_prtl` + `CJ_BEAR_BOTTLE`, `17:00..04:00`). |
| `[RainWalker] Enabled` | `1` | Outdoor rain-umbrella walkers (`lp_umbrella` model `19890` via `modloader/lively-peds/` + `C_LIVELY_PEDS/lp_rain_shield`) during rain with clear overhead sky; closes on shelter, clear weather, or vehicle entry. |
| `[StreetPause] Enabled` | `1` | Daytime phone check (`C_LIVELY_PEDS/lp_phone_check` + `cellphone` 330) and watch-check pause (`PLAYIDLES/time`, `07:00..22:00`). |
| `[VendingUse] Enabled` | `1` | Silent vending-machine use (`VENDING/VEND_Use`) at curated outdoor vending spots (all hours, `G_MOD_DATA` spot leases). |
| `[Roadwork] Enabled` | `1` | Single-worker curb maintenance (`C_LIVELY_PEDS/lp_work_dig` + `CJ_SHOVEL` 2228) at curated spots (`07:00..17:00`, `G_MOD_DATA` spot leases). |
| `[Busker] Enabled` | `1` | Silent street performer (`RAPPING/RAP_B_Loop`) at curated plazas/promenades (`14:00..23:00`, `G_MOD_DATA` spot leases). |

## How selection and a sip run

```mermaid
stateDiagram-v2
    [*] --> Prepare: owner scheduler (calm walker) or debug export
    Prepare --> Stand: eligible, slots 0-2 empty on 2 ticks,<br/>clip and can loaded
    Stand --> Drink: standing still, PrePerformBlocker clear,<br/>can in hand
    Drink --> [*]: clip's own clock reached its end
    Prepare --> [*]: not ready in 8 s, walker untouched
    Stand --> [*]: danger, replaced, pre-perform refused, gone
    Drink --> [*]: danger, replaced, cut, frozen, can lost, m_giveAway
```

[scheduler.cpp](../modpack/mods/lively-peds/scheduler.cpp) selects safe owned walkers and tracks cooldowns/diagnostics, [sip.cpp](../modpack/mods/lively-peds/sip.cpp) drives the break state machine, and [game_sa.cpp](../modpack/mods/lively-peds/game_sa.cpp) performs all native accesses.

- **Owner-only, bounded cadence.** Mirrors (`owner != local`) are never scheduled and never have ownership requested. At most one drink break is active per owner.
- **Unannounced civilians (`netId == 0`) are eligible online.** Verified in T11 (`ambient/far-owner`): a distant guest simulates local street civilians with `netId == 0` until another player approaches, keeping the same pool handle and model on announcement (`0 -> non-zero`). Identity is tracked by `(handle, model)` rather than `(owner, netId)`, and losing `netId` (`non-zero -> 0`) does not cancel or count as actor destruction.
- **`m_giveAway` vs destruction.** `Peds::Ambient` (`ambient::Ped::eligible`) drops to `0` when a ped is queued in `m_giveAway`, fading out, or claimed by a script brain. During `Prepare` that refuses the ped as `ineligible`; during `Stand`/`Drink` it ends the break cleanly, aborting our own slot-1 task (only if still ours) and deleting our can before handover. On actual destruction, owner change, death, or model change, the ped is never touched and only our independently owned can is deleted.
- **Conservative safety checks at selection AND immediately before performance.**
  - Outdoor free roam only (`!saving && !mission && !scene && !prologue`, local player alive, outdoors, `wanted == 0`).
  - Civilians only (`PED_TYPE_CIVMALE` / `PED_TYPE_CIVFEMALE`) passing `Peds::Ambient` (`eligible == 1`), on foot, outdoors (`area == 0`), uninjured (`damageTime >= 5 s` ago and `health >= 90%`), actively wandering (`primary[3/4] == 912`, `move == 4`, not jogging/running/sprinting, not crossing a road subtask 227), no active reactions (`primary[0..2]` empty), empty hands (unarmed, secondary slots 0/1/4 empty), no pending/running script task records, no hazard (air, water, ducking, in vehicle, attached, targeted object, skater walk group 138, missing model), no nearby/approaching vehicle obstruction (`VehiclePool` scan), at least 50 free tasks in the task pool, clear of players (`MinRangeM..MaxRangeM` from local, `>= 2.5 m` from peers), clear of nearby danger (`>= 18 m` from dead/hurt/firearm-wielding peds or wanted players), clear of crowds (`>= 2.0 m` from other peds), and calm for `CalmMs` across >= 2 scans.
  - Immediately before creating the can and playing the clip (`Phase::Stand -> Drink`), `PrePerformBlocker` rechecks every invariant (except our own stand task in slot 1 and `move <= PEDMOVE_STILL`). If any check fails, the stand task is aborted cleanly and no can is created.
- **The walk stays.** Both tasks go into primary slot 1 (temporary reactions). The wander in slot 3 or 4 is never removed, so there is nothing to restore.
- **Two empty ticks first.** The game forgets its last temporary event only on a tick that finds slot 1 empty.
- **Standing before drinking.** `CTaskSimpleRunNamedAnim` does not stop a walker, so `CTaskSimpleStandStill` runs first and the drink clip replaces it.
- **The clip's clock decides.** A sip counts as completed only if the animation's own clock reached its end (`clipTime + slack >= clipTotal - 0.01 s`).
- **Cooldowns and diagnostics.** Completed/interrupted breaks cool down both `(handle, model)` (`PedCooldownSec`) and the street grid cell (`AreaCooldownSec`); `Prepare` timeouts apply only a short 15 s ped retry cooldown and leave the area unblocked. All cooldowns, calm streaks, and recovery trackers expire automatically on identity/model mismatch, world change (`world` bump), disable, reset, or hot-reload shutdown, leaving zero retained resources. `LivelyPeds.log` records phase transitions and diagnostic totals (`scans`, `candidates`, `eligible`, `autoStarted`, `completed`, `interrupted`, `prePerformRefused`, `recovered`, `worldResets`, and refusal counts by reason).
- **Other players** see the clip and can through core `Peds.cpp` and `Props.cpp` replication. The mod sends no packets.

### The can

`CJ_JUICE_CAN` (model 2601) in the left hand, offset (0.1, 0.1, 0) on the bone, as the game's own scripts hand it out with these clips.

- **Only the owner makes one.** Core `Props.cpp` mirrors held objects on owned shared peds, including to players without this mod.
- **No empty-handed sip.** If the can cannot be made, or something takes it away, the sip ends (`no-drink`, `drink-lost`).
- **Always deleted by the mod.** `CTaskSimpleHoldEntity`'s destructor only marks the can for removal (processed for moving objects only), and aborting drops it. The mod verifies pool index, generation, object address, and `CObject` vtable `0x866F60` before calling `CWorld::Remove` + deleting destructor, and clears secondary slot 4 only if our exact hold task is still there.
- **Never saved and not culled:** object type 6 (`OBJECT_MISSION2`).

## Test it

```
python tools/test.py --native lively-peds
python tools/test.py --native props
python tools/test.py --native peds
python -m unittest modpack.tests.test_lively_evidence modpack.tests.test_mod_registry modpack.tests.test_packaging
python tools/test.py lively-peds/paired-roam --coop --observer guest --timeout 210 --instance dist/lively-peds/instance
python tools/test.py lively-peds/paired-far --coop --observer host --timeout 210 --instance dist/lively-peds/instance
python tools/test.py lively-peds/paired-sip --coop --observer host --timeout 240 --instance dist/lively-peds/instance
python tools/test.py lively-peds/paired-drink --coop --observer host --timeout 280 --instance dist/lively-peds/instance
```

The first four commands run offline without GTA:
- `--native lively-peds` runs 25 deterministic cases against a fake `Game` (`sip.cpp` + `scheduler.cpp`): clip completion/freezing/cuts/danger/replacement/identity/can lifecycle, automatic calm selection, distant-guest `ID 0 -> announced -> ID 0 -> new ID` convergence, every exclusion reason, ped/area cooldown expiration, pre-perform recheck refusal, `m_giveAway` vs destruction, async prepare timeout, `ped-robbery` interop (owner & peer), 25 disable/reset cycles, post-sip walk recovery diagnostics, and 1.0 US version-gate / `0x53E981` non-`E8` refusal / two-mod load-order chaining.
- `test_lively_evidence` verifies synthetic timelines and negative controls for `paired-sip`, `paired-drink`, `paired-roam`, and `paired-far`.

Live paired cases:
- **`lively-peds/paired-roam`** (`--observer guest`): both clients have `LivelyPeds.asi` (`Auto=1`) on a real Idlewood/Ganton busy street with normal traffic and gangs (no `QuietStreet()`). Verifies an unforced drink break on both clients, non-zero street refusal counts, single held can and clean removal, mirror non-interference, walking recovery, and clean disable/reset with zero retained resources.
- **`lively-peds/paired-far`** (`--observer host`): distant guest owns Idlewood at ~555 m (`netId == 0`), host starts at Ganton and approaches mid-break. Verifies unforced `ID 0` initiation on the distant guest, `ID 0 -> announced` transition on the same handle and model with no restart or duplicate can, mirror playback and non-interference, recovery, and clean disable/reset.
- **`lively-peds/paired-sip`** and **`lively-peds/paired-drink`**: scripted acts (`LivelyPair.h` disables automatic selection via `LivelyPedsSetAutoV1(0)` before running scripted acts).

Build and create a runnable enabled managed instance under `dist/`:

```
python tools/build.py client server lively_peds
python tools/modpack.py create-instance --base "<GTA_SA_1.0_US_DIR>" --out dist/lively-peds/instance --enable lively-peds
```

## Native access

GTA SA 1.0 US only. **Update this section in the same commit as any change to native access.**

Proof levels: L0 named in the source; L1 bytes checked in the file; L2 disassembly shows the arguments or the use of the offset; L3 seen in the running game with the pack's plugins. The paired probes record the first 8 bytes at each code address (`native ...` event), which is the check for L3.

### What the mod adds

All on the game thread, except LP-34, which runs once while the DLL loads (with hot reload, on the game thread too). Reads happen once per idle scan (`ScanIntervalMs`) for nearby owned civilians and each tick while a sip is active; calls happen once per sip unless noted.

| ID | Kind | Location | Purpose | Shared with, and what happens | Proof |
|---|---|---|---|---|---|
| LP-01 | API | `CoopGetAmbientPedApiV1`, version 1: `frame`, `resolve`, `enumerate` | identity, owner, `Peds::Ambient` eligibility, world, players | read only; no claim on a civilian exists. Missing/incompatible API logs once and stays inactive | L0 |
| LP-30 | call redirect | `0x53E981`, 4 bytes after `E8` | the mod's tick | client, hot reload host and most mods; each calls the one before it. Not `E8`: the mod stays off and logs it without modifying bytes. Never restored, so never unload the standalone DLL | L1 |
| LP-20 | read | `CPed+0x47C` +4: primary slots 0-4, secondary 5-10 | is it free, is it still our task | read only here; written by LP-27 and LP-43 | L2 |
| LP-21 | read | `CPed+0x534` move state, `+0x46C` bits 8 (`InVehicle`), 9 (`IsInTheAir`), 26 (`IsDucking`), `+0x40` bits 8 and 27 (water) | standing/walking/running, vehicle, air, ducking, water | read only | L0 |
| LP-22 | read | `0xB744A8` task pool: objects, generations, size | our task's identity, room for a new one | a limit adjuster may enlarge it: the size is read | L2 |
| LP-23 | read | `0xC0B1E8` script task records, 128 of 20 bytes | is a script's order pending | client, same table | L0 |
| LP-24 | call | `0x61A5A0` `CTask::operator new` | a task of 0x20, 0x64 or 0x3C bytes; `0x61A5B0` gives one back that was never built | null when the pool is full; 50 are left free | L2 |
| LP-25 | call | `0x62F310` `CTaskSimpleStandStill(int, bool, bool, float)` | stand | - | L2 |
| LP-26 | call | `0x61A990` `CTaskSimpleRunNamedAnim(name, block, flags, blend, time, 4 bools)` | drink; time -1 plays it through, 0 would end it at once | - | L2 |
| LP-27 | **write** by call | `0x681AF0` `CTaskManager::SetTask`, slot 1 | put our task in, take it out | the game's temporary reactions and any mod that sets slot 1. Written only when empty or ours | L2 |
| LP-28 | virtual call | task vtable 2 `GetSubTask`, 4 `GetTaskType`, 6 `MakeAbortable` | what a task is; end ours | - | L2 for types 401 and 203 |
| LP-31 | call | `0x4087E0` `RequestModel`, flag 2 | the `VENDING` file | the client asks the same way for its copies. The flag is shared, so the mod never clears it | L1 |
| LP-32 | read | animation tables, their addresses taken from `0x408A76`, `0x4D39A5`, `0x4CDE57`; count at `0xB4EA30` | find the clip | limit adjusters move them; same method as the client | L1 |
| LP-33 | call | `0x4D15E0`, `0x4D6AB0` first and next animation, `0x53CF30` name key, `0x54FF90` ped of a handle | the clip's own time | read only | L0 |
| LP-34 | read | version gate: PE entry point `0x424570`, image size `0x1177000`, module base `0x400000`, and `0x94BF` at `0x82457C` | run on 1.0 US only | read only. Any other value: the mod stays off and logs `unsupported game` | L1 |
| LP-35 | read | `CEntity+0x18` RenderWare object (a ped's clump) | animations; null ped refused | read only | L2 (`0x61BB46`) |
| LP-36 | read | `CAnimBlendAssociation`: `+0x14` hierarchy, `+0x18` blend, `+0x1C` blend change, `+0x20` time | which clip plays, how far it is, whether it fades out | read only | L2 (`0x4D13DE`, `0x4D149A`, `0x4D1497`, `0x4D13E1`) |
| LP-37 | read | `CAnimBlendHierarchy`: `+0x00` name key, `+0x0C` block index, `+0x10` total time; 0x18 bytes each | find the clip by name, know its end | read only | L2 (`0x4D3A10`, `0x4D49D6`, `0x4D13E4`, `0x4D3A14`) |
| LP-38 | read | `CAnimBlock`: `+0x00` name, `+0x10` loaded (byte), `+0x14` first animation, `+0x18` count; 0x20 bytes each | is the clip's file in memory, where are its animations | read only | L2 (`0x4D3957`, `0x4D492D`, `0x4D39F4`, `0x4D39F7`, `0x4D396B`) |
| LP-40 | call | `0x4C5940` `CModelInfo::GetModelInfo(name, &index)`, model info vtable 4 | find `CJ_JUICE_CAN` by name | read only | L1 |
| LP-41 | read, call | load state table from `0x47EFFF` (`80 3C 95`), 0x14 bytes each; `0x4087E0` flag 8 | is the can's model in memory, ask for it | limit adjusters move the table; flag 8 (`KEEP_IN_MEMORY`) avoids clearing shared flags | L1 |
| LP-42 | call | `0x5A1F60` `CObject::Create`, `0x446F90` `UpdateRW`, `0x532B00` `UpdateRwFrame`, `0x563220` `CWorld::Add`, `0x550020` handle | make the can, once per sip | object pool (`0xB7449C`): refused with 20 or fewer free | L2 (`0x46979B..0x469878`) |
| LP-43 | **write** by call | `0x6913A0` `CTaskSimpleHoldEntity`, `0x681B60` `CTaskManager::SetTaskSecondary`, slot 4 | put the can in the hand, take our task out | partial animations, emotes, mods using secondary slot 4. Written only when empty or ours | L2 |
| LP-44 | read | `CTaskSimpleHoldEntity+0x08` held object | is our can still in it | read only | L2 (`0x6913C9`) |
| LP-45 | **write** | `CObject+0x13C` = 6 (1 byte), `CEntity+0x1C` bit 0 = 0, `+0x2F` area | never saved, no collision, the ped's interior | only on our own object, before it is in the world | L2 (`0x4697C1`, `0x693D4E`), area L0 |
| LP-46 | read | object pool: 0x19C bytes each, generations, size; `CObject` vtable `0x866F60` | is it still our can | read only | L2 (`0x5A185B`, `0x5A1FB0`) |
| LP-47 | call | `0x563280` `CWorld::Remove`, `CObject` vtable 0 (deleting destructor) | remove the can | only after LP-46 (`0x615EA5`) | L2 |
| LP-48 | read | `CPed+0x718` weapon slot, `+0x5A0` weapons | refuse a ped holding a weapon | read only | L0 |
| LP-49 | read | `CEntity+0x22` (`uint16_t` `ModelIndex`) | track `(handle, model)` stability and cooldown expiration | read only; same offset as `Peds.cpp` | L0 |
| LP-50 | read | `CPed+0x540` (`Health`), `+0x544` (`MaxHealth`) | refuse injured walkers (`< 90%` max health) | read only; same offsets as `Game.h` | L0 |
| LP-51 | read | `CPhysical+0xFC` (`AttachedTo`), `CPed+0x71C` (`TargetedObject`) | refuse attached or combat-targeting walkers | read only; same offsets as `Game.h` | L0 |
| LP-52 | read | `CPed+0x4D4` (`m_nAnimGroup == 138` skate walk set) | exclude roller-skaters | read only; same offset as `Peds.cpp:496` | L0 |
| LP-53 | read | `0xB74494` `VehiclePool` (0xA18 bytes each): `+0x36` type, `+0x14`/`+0x04` position, `+0x44` `MoveSpeed` | refuse spots obstructed by nearby (`< 3.2 m`) or approaching (`< 7.5 m`) vehicles | read only; pool size read dynamically | L0 |
| LP-54 | read | `0xB70153` (`CClock::ms_nGameClockHours`), `0xB70152` (`CClock::ms_nGameClockMinutes`), 1 byte each | time-of-day gating for experimental shopper (`08:00..21:00`) and street cleaner (`05:00..09:00`) routines | read only; synced across clients by core `World.cpp` | L0 |
| LP-55 | API | `CoopSendModPacket`, `CoopSetModPacketCallback` (`G_MOD_DATA`, tag `0x4C565044` `"LVPD"`) | cross-owner spot-lease coordination (`Claim`/`Release`, 16-byte versioned packet, lower-peer-wins tie-break) for experimental street cleaner | read/broadcast only when cleaner routine is active; callback cleared in `HotReloadShutdown` | L0 |
| LP-56 | call | `0x4D4410` `CAnimManager::BlendAnimation`, `CAnimBlendAssociation` `+0x0E` (`m_nAnimGroup` = `-1`), `+0x1C` (`BlendDelta`), `+0x2E` (`Flags`) | blend (`F_PARTIAL | F_SECONDARY | F_LOOPED`) and cleanly fade out custom partial overlays (`C_LIVELY_PEDS/lp_carry_bag`, `lp_rain_shield`, loaded by `Emotes.cpp` from `coop/anims/lively_peds.ifp`) while walking | same call as `Peds.cpp` / `Anims.cpp`; `F_SECONDARY` prevents walking mirror `SetMoveAnim` from fading the overlay, and `+0x0E = -1` lets `CaptureAnim` replicate it | L0 |
| LP-57 | read | `0xC81324` (`CWeather::Rain`, float), `0xC81320` (`OldWeatherType`), `0xC8131C` (`NewWeatherType`) | detect rain weather for `[RainWalker]` | read only; synced across clients by core `World.cpp` | L0 |
| LP-58 | call | `0x56A490` `CWorld::GetIsLineOfSightClear` (vertical ray `+1 m..+15 m`, buildings + objects) | confirm clear overhead sky for `[RainWalker]` and stop immediately under shelter/roofs | read only; same function used by `Emotes.cpp` | L0 |
| LP-59 | read | `FindPlayerPed(0)` `+0x558` (`CurrentRotation`) | prefer pedestrians in front of the player's facing direction (skipping peds behind the player) so activities happen where the player is looking | read only; same field used by `Peds.cpp` | L0 |

No inline hook, no patch of game code apart from LP-30, no packet and no script command.

### What it relies on in the client

- `Peds.cpp` `CaptureAnim`, `ApplyMirror`: one action animation per ped replicated by file/clip name.
- `Props.cpp`: scans owned shared peds every 100 ms (`G_PROP`, reliable/ordered); clears held copy on ID loss and ignores wrong-owner messages.
- `Peds.cpp` `StopReplay` delete-callback mark: stops only client-replayed associations when a mirror becomes local (hand-over, peer leave, session end).
- `Peds.cpp` `Peds::Ambient`: exposed as `ambient::Ped::eligible`; filters mission/script/special/wave/brain/fade-out/player-group/`m_giveAway` peds.

### Existing client detours on these paths

None is new, and the mod adds none at these addresses.

| Address | Function, first bytes in the file | Hooked in | Matters here |
|---|---|---|---|
| `0x464790` | `CRunningScript::GetPointerToScriptVariable`, `8B 41 14 83 EC 08` | `Missions.cpp` | Not used: the mod runs no script commands. |
| `0x4CF190` | `CAnimBlendClumpData::ForAllFrames`, `56 8B F1 8B 46 08` | `Patches.cpp` | **Yes, every frame of the clip.** Acts only if all animations on a ped end together. |
| `0x611FC0` | `CPopulation::ManagePed`, `51 56 8B 74 24 0C` | `Population.cpp` | **Yes.** `RequestOwnership` handover during a sip (`handed-over`) passed in `paired-drink` runs 2 and 3 (both directions); for a handover off-screen beyond 25 m, `Peds::Adopt` renews the `+0x54C` grace timer. |
| `0x615DC0` | `CPopulation::ManageObject`, `51 56 8B 74 24 0C` | `Patches.cpp` | Never deletes our can (type 6, jump table `0x59F13C`). |
| `0x5A1910` | `CObject::DeleteAllMissionObjects`, `51 53 8B 1D 9C 44 B7 00` | `Patches.cpp` | Runs on world load; the mod waits until `restarting == 0` and then reconciles its can. |

### Interop, load order and shutdown status

- **Version gate, non-`E8` refusal, load-order chaining, missing API, and `ped-robbery` interop:** verified offline in `--native lively-peds` (`install-and-load-order`, `ped-robbery-interop`, `disable-reset-cycles`, `giveaway-vs-destruction`). Live multi-mod execution alongside `PedRobbery.asi` / other `0x53E981` plugins remains untested live (the `--coop` harness sandboxes `scripts/` to `LivelyPeds.asi` alone; both `LivelyPeds.asi` and `PedRobbery.asi` are installed together in `dist/lively-peds/instance` for manual play).
- **Hot reload (development):** `HotReloadShutdown` and `Enabled=0` config reload call `Scheduler::Disable()` on the game thread, ending only our own task, removing our can, and clearing all cooldowns and trackers.
- **Peer leave / resync / save load:** bumps `frame.world`; ends active break, removes can (outside `restarting`), and clears all cooldowns and trackers.

### Not supported

- **Switching the released file off during the game.** Standalone `LivelyPeds.asi` reads its INI once at load.
- **`FreeLibrary` on the released file.** Its call redirect at `0x53E981` is never restored; only the hot-reload copy can unload.
- **Unloading while a world loads.** `Cancel` touches nothing during `restarting`; the load removes the can.
- **Moving a sip seamlessly to another player.** Handover ends the break cleanly.

### Known conflicts

- **Ped Robbery** (on by default) gives civilians tasks and can request ownership. There is no shared civilian claim. On the owner side, `Sip` detects slot-1 replacement or `CLEAR_CHAR_TASKS` on the next tick, removes the can, and never restores over `PedRobbery`'s task; on the peer side, `m_giveAway` (`eligible == 0`) ends the break and removes the can before handover. Verified offline in `ped-robbery-interop`.
- **Another mod writing slot 1 directly** replaces our task; `Sip` detects `!ours` and lets go cleanly.
- **Third-party plugins** patching `0x53E981` with a non-`E8` opcode cause `LivelyPeds.asi` to stay inactive and log `tick call not found`.
