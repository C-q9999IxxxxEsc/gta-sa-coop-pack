# Lively Peds (`LivelyPeds.asi`)

An experiment: passers-by with something to do. So far it can play one interruptible sip, with a can in the hand, on a civilian this game owns. Nothing starts by itself. The mod is off by default and not part of a release.

**State:** on 2026-12-26 all eleven acts of `paired-drink` passed in the game, with the guest and with the host owning the walkers. `paired-sip` with the can has not passed yet: its three acts with a shot tested nothing, since a fault of the test kept the guns from firing. That is repaired, not run. At the peak of the sip the can is at the height of the eyes, not at the lips, and the first can appeared on the other side up to 0.34 s after the clip. Before the can, on the same day, all eight acts of [`paired-sip`](#test-it) passed in the game, once with the guest and once with the host owning the walkers. The observer in `late-view` joined the clip at 1.4 to 1.5 s. Not tested: many sips in a row, a busy street, a hand-over or a disconnect during a sip, other gameplay mods beside it, and the [load order and shutdown cases](#not-tested-load-order-and-shutdown).

In Ganton a walker sometimes flees before its sip: civilians dislike gang members (event 37, source model 105, 8 m away). The mod then refuses with `reacting` and leaves the walker alone.

## How a sip runs

```mermaid
stateDiagram-v2
    [*] --> Prepare: debug export
    Prepare --> Stand: eligible and slots 0-2 empty on two ticks,<br/>clip and can in memory
    Stand --> Drink: standing still, can in the hand
    Drink --> [*]: the clip's own time reached its end
    Prepare --> [*]: not ready in 8 s, walker untouched
    Stand --> [*]: danger, replaced, gone
    Drink --> [*]: danger, replaced, cut, frozen, can lost
```

[sip.cpp](../modpack/mods/lively-peds/sip.cpp) decides, [game_sa.cpp](../modpack/mods/lively-peds/game_sa.cpp) touches the game.

- **The walk stays.** Both tasks go into primary slot 1 (the game's temporary reactions). The wander in slot 3 or 4 is never removed, so there is nothing to restore.
- **Two empty ticks first.** The game forgets its last temporary event only on a tick that finds slot 1 empty. Filling it in the same gap could make the game drop later events.
- **Standing before drinking.** The animation's task does not stop a walker, so a stand-still task comes first and the drink replaces it.
- **The clip's clock decides.** A sip counts only if the animation itself reached its end. The time standing, the time in the slot and the clip's time are kept apart. An empty slot can also mean that an event cut the clip.
- **Only our own task is removed.** It is recognised by its address and its pool slot's generation. If something else is in slot 1, the mod lets go.
- **A changed owner or ID, or a death:** the mod leaves the ped alone and removes only its can.
- **A changed world number:** it changes with a new game, and also when a player leaves or starts over. Then the ped and our tasks are still there, so the sip ends and the can goes. During a load nothing is touched.
- **An ID that comes and goes is no change.** The client takes a walker's network ID back when no other player is near, and gives a new one later. A sip goes on through that. Starting one on a walker without an ID needs `allowUnannounced`.
- **Other players** see the clip through the client's normal pedestrian sync. The mod sends no packets.

### The can

`CJ_JUICE_CAN` (model 2601) in the left hand, offset (0.1, 0.1, 0) on the bone, as the game's own scripts hand it out with these clips.

- **Only the owner makes one.** The client already shows what a shared ped holds (`Props.cpp`), also to a player without this mod. A second can made on the other side would be a duplicate.
- **It comes with the clip and goes in the tick that ends the sip.** It appears in the hand and vanishes from it: no stock clip takes a can out or puts it away.
- **No empty-handed sip.** If the can cannot be made, or something takes it away, the sip ends (`no-drink`, `drink-lost`).
- **The object is ours, the hold task is the game's.** The task in the secondary slot 4 can end, drop the can or go with its ped without telling us. Its destructor only marks the can for removal, and that mark is read for moving objects alone. So the mod always deletes the can itself.
- **It is recognised by address, pool generation and class.** Something new in the same slot is left alone. The hold task is taken out only if it is still ours.
- **Never saved and not culled:** object type 6, as the client uses for its own copies.

`VEND_Drink2_P` (left arm, 3.33 s) is the first choice because it leaves the right arm alone. `VEND_Drink_P` (both arms, 1.33 s) is the comparison. Which one looks better is open.

## Test it

```
python tools/test.py --native lively-peds
python tools/test.py --native props
python tools/test.py --native peds
python -m unittest modpack.tests.test_lively_evidence
python tools/test.py lively-peds/paired-sip --coop --observer host --timeout 240 --instance dist/lively-peds/instance
python tools/test.py lively-peds/paired-sip --coop --observer guest --timeout 240 --instance dist/lively-peds/instance
python tools/test.py lively-peds/paired-drink --coop --observer host --timeout 280 --instance dist/lively-peds/instance
python tools/test.py lively-peds/paired-drink --coop --observer guest --timeout 280 --instance dist/lively-peds/instance
```

The first four need no game. The others start two clients each, with the guest and then the host owning the walkers. Both cases share [LivelyPair.h](../tools/gameplay_tests/probe/LivelyPair.h).

`props` runs the real `Props.cpp` of two players over a fake world and delivers its messages late, twice, in another order, cut short or as another player's. `peds` runs the real `Peds.cpp` over a fake animation list: every way a copy becomes this game's own ped, with and without a replayed clip on it.

`paired-sip` plays eight acts, with the mod on both clients:

| Act | Shows |
|---|---|
| `drink2-cold` | first use, with the clip's file not yet in memory on either side; wander in slot 4 |
| `drink-released` | the other clip, on a ped a script let go (wander in slot 3) |
| `owner-shot`, `peer-shot` | a real pistol shot by either player during the clip |
| `shot-standing` | a shot before the clip begins |
| `new-order` | another script's task during the clip |
| `early-cut` | the clip's task aborted, and the ped goes on standing |
| `late-view` | the observer comes back in the middle of the clip |

`paired-drink` plays eleven. Here **the observer does not have the mod**:

| Act | Shows |
|---|---|
| `man`, `woman`, `short-clip` | the can through raise, sip and lower on three models and both clips, with pictures of each phase from both clients |
| `raise-shot`, `lower-shot` | a shot by the owner early in the raise, by the other player on the way down |
| `switched-off` | the mod's own cancellation, as when it is disabled or unloaded |
| `dies`, `removed`, `handed-over` | the walker dies, leaves the world, or goes to the other player |
| `goes-away` | the other player leaves its range during the clip and returns: ID lost, then a new one |
| `kept-drink` | the control: the mod is told to leave the can behind. The act passes only if the checker finds it on both clients |

Each client records every can in its game, whoever made it: where it is, and where the walker's left hand and head are. Allowed after the sip: 100 ms on the owner, 600 ms on the observer. A can that nobody holds may show for 300 ms.

- **Can and hand are compared one frame apart.** A sample is taken after the game has moved the ped and before it draws, so the can is still in the hand of the frame before. Compared within one frame, a good can seemed up to 0.44 m off while the arm went up.
- **At most 0.20 m from that hand.** A well held can is at 0.14 m.
- **No bones, no evidence.** The game does not move the bones of a ped it does not draw: hand and head are in one place then. Such samples count as not measured, and an act with over 20% of them fails. So both cameras look at the walker in every act.
- **Each copy's slide is measured by itself.** An observer who comes back sees a new copy, at its owner's place.

The probe only records. [lively_peds.py](../tools/gameplay_tests/lively_peds.py) recomputes progress, lag, displacement and recovery from the samples of both clients, and lists what could not be tested. Before each act the walker must be calm for 0.7 s. One that reacts to something else is replaced and the row says `disturbed before the sip`; `events` names what it reacted to. Both games run on one PC, so its clock can compare the two clips directly. The game moves a clip on by 60 ms at most in one frame, so the checker counts a longer frame as 60 ms.

## Native access

GTA SA 1.0 US only. **Update this section in the same commit as any change to native access.**

Proof levels: L0 named in the source; L1 bytes checked in the file; L2 disassembly shows the arguments or the use of the offset; L3 seen in the running game with the pack's plugins. The paired probe records the first 8 bytes at each code address (its `native ...` event), which is the check for L3. So far only the client and this mod were loaded there, so nothing below counts as L3 yet.

### What the mod adds

All on the game thread, except LP-34, which runs once while the DLL loads (with hot reload, on the game thread too). Reads happen each tick while a sip is active, calls once per sip unless noted.

| ID | Kind | Location | Purpose | Shared with, and what happens | Proof |
|---|---|---|---|---|---|
| LP-01 | API | `CoopGetAmbientPedApiV1`, version 1: `frame`, `resolve` | identity, owner, world | read only; no claim on a civilian exists | L0 |
| LP-30 | call redirect | `0x53E981`, 4 bytes after `E8` | the mod's tick | client, hot reload host and most mods; each calls the one before it. Not `E8`: the mod stays off and logs it. Never restored, so never unload the DLL | L1 |
| LP-20 | read | `CPed+0x47C` +4: primary slots 0-4, secondary 5-10 | is it free, is it still our task | read only here; written by LP-27 and LP-43 | L2 |
| LP-21 | read | `CPed+0x534` move state, `+0x46C` bit 9, `+0x40` bits 8 and 27 | standing, in the air, in water | read only; water bits not tried | L0 |
| LP-22 | read | `0xB744A8` task pool: objects, generations, size | our task's identity, room for a new one | a limit adjuster may enlarge it: the size is read | L2 |
| LP-23 | read | `0xC0B1E8` script task records, 128 of 20 bytes | is a script's order pending | client, same table | L0 |
| LP-24 | call | `0x61A5A0` `CTask::operator new` | a task of 0x20, 0x64 or 0x3C bytes; `0x61A5B0` gives one back that was never built | null when the pool is full; 50 are left free | L2 |
| LP-25 | call | `0x62F310` `CTaskSimpleStandStill(int, bool, bool, float)` | stand | - | L2 |
| LP-26 | call | `0x61A990` `CTaskSimpleRunNamedAnim(name, block, flags, blend, time, 4 bools)` | drink; time -1 plays it through, 0 would end it at once | - | L2 |
| LP-27 | **write** by call | `0x681AF0` `CTaskManager::SetTask`, slot 1 | put our task in, take it out | the game's temporary reactions and any mod that sets slot 1. Written only when empty or ours | L2 |
| LP-28 | virtual call | task vtable 2 `GetSubTask`, 4 `GetTaskType`, 6 `MakeAbortable` | what a task is; end ours | - | L2 for types 401 and 203 |
| LP-31 | call | `0x4087E0` `RequestModel`, flag 2 | the `VENDING` file | the client asks the same way for its copies. The flag is shared, so the mod never clears it: the small file stays in memory | L1 |
| LP-32 | read | animation tables, their addresses taken from `0x408A76`, `0x4D39A5`, `0x4CDE57`; count at `0xB4EA30` | find the clip | limit adjusters move them; same method as the client | L1 |
| LP-34 | read | version gate: PE entry point `0x424570`, image size `0x1177000`, module base `0x400000`, and the value `0x94BF` at `0x82457C` | run on 1.0 US only | read only. Any other value: the mod stays off and logs `unsupported game` | L1; passed in the test runs (`ready` in the log) |
| LP-35 | read | `CEntity+0x18` RenderWare object (a ped's clump) | the way to its animations; none: the ped is refused | read only | L2 (`0x61BB46`) |
| LP-36 | read | `CAnimBlendAssociation`: `+0x14` hierarchy, `+0x18` blend, `+0x1C` blend change, `+0x20` time | which clip plays, how far it is, whether it fades out | read only | L2 (`0x4D13DE`, `0x4D149A`, `0x4D1497`, `0x4D13E1`) |
| LP-37 | read | `CAnimBlendHierarchy`: `+0x00` name key, `+0x0C` block index, `+0x10` total time; 0x18 bytes each | find the clip by name, know its end | read only | L2 (`0x4D3A10`, `0x4D49D6`, `0x4D13E4`, `0x4D3A14`) |
| LP-38 | read | `CAnimBlock`: `+0x00` name, `+0x10` loaded (byte), `+0x14` first animation, `+0x18` number of animations; 0x20 bytes each | is the clip's file in memory, where are its animations | read only | L2 (`0x4D3957`, `0x4D492D`, `0x4D39F4`, `0x4D39F7`, `0x4D396B`) |
| LP-40 | call | `0x4C5940` `CModelInfo::GetModelInfo(name, &index)`, model info vtable 4 | find `CJ_JUICE_CAN` by name | read only | L1 |
| LP-41 | read, call | load state table, its address taken from `0x47EFFF` (`80 3C 95`), 0x14 bytes each; `0x4087E0` with flag 8 | is the can's model in memory, ask for it | limit adjusters move the table; same method as the client. Flag 8 is what the game uses for its own peds: no shared flag is cleared | L1 |
| LP-42 | call | `0x5A1F60` `CObject::Create(model, bool)`, `0x446F90` `UpdateRW`, `0x532B00` `UpdateRwFrame`, `0x563220` `CWorld::Add`, `0x550020` handle of an object | make the can, once per sip | the object pool (`0xB7449C`): refused with 20 or fewer free | L2 (as the script command does at `0x46979B` to `0x469878`) |
| LP-43 | **write** by call | `0x6913A0` `CTaskSimpleHoldEntity(object, offset, node, flags, anim, group, bool)`, `0x681B60` `CTaskManager::SetTaskSecondary`, slot 4 | put the can in the hand, take our task out | the game's partial animations, emotes, any mod that sets this slot. Written only when empty or ours | L2 |
| LP-44 | read | `CTaskSimpleHoldEntity+0x08` held object | is our can still in it | read only | L2 (`0x6913C9`) |
| LP-45 | **write** | `CObject+0x13C` = 6 (1 byte), `CEntity+0x1C` bit 0 = 0, `+0x2F` area | never saved, no collision, the ped's interior | only on our own object, before it is in the world | L2 (`0x4697C1`, `0x693D4E`), area L0 |
| LP-46 | read | object pool: objects of 0x19C bytes, generations, size; `CObject` vtable `0x866F60` | is it still our can | read only | L2 (`0x5A185B`, `0x5A1FB0`) |
| LP-47 | call | `0x563280` `CWorld::Remove`, `CObject` vtable 0 (deleting destructor) | remove the can | only after LP-46. The game deletes objects the same way (`0x615EA5`) | L2 |
| LP-48 | read | `CPed+0x718` weapon slot, `+0x5A0` weapons | a hand that holds a weapon is refused | read only | L0 |
| LP-33 | call | `0x4D15E0`, `0x4D6AB0` first and next animation, `0x53CF30` name key, `0x54FF90` ped of a handle | the clip's own time | read only | L0 |

No inline hook, no patch of game code apart from LP-30, no packet and no script command.

How the game lets go of a held object, from its code: aborting the hold task (`0x693BD0`) drops it (`0x6930F0`). The destructor (`0x691630`) sets bit 11 of `+0x1C` instead, but only once the task has run. An object of type 3 would be deleted by the population when it is over 54.5 m from the player, or over 25 m and off his screen (`0x615EB9`), even in front of another player. Type 6 is not.

### What it relies on in the client

- `Peds.cpp` `CaptureAnim`, `ApplyMirror`: one action animation per ped goes to the other games, by the names of its file and clip. A stronger or later partial animation takes its place.
- `Props.cpp`: every 100 ms it looks for what the player's own and shared peds hold, and tells the others (`G_PROP`, reliable and in order). They hang a copy on the same bone. Two rules came with the can:
  - a held thing goes when its ped loses its ID. Before, the other side showed it loose in the air for as long as it existed, or 30 s;
  - only the player who owns a ped can say what it holds. Before, any player's message, or a late one of the former owner, was shown.
  - An older client still does both, but understands the messages: none changed.
- If the hold task goes before the mod's tick (a ped deleted by the game), a scan can fall in between. The other side then shows the can loose until the next scan.
- `Peds.cpp`, when a copy becomes this game's own ped (hand-over, its player left, session end, kept in a car): the clip replayed on it stops, with the 0.25 s fade the client uses anyway. Before, the new owner's walker went on drinking without a can, for 2.6 s on 2026-12-26.
  - The client marks what it blended itself with a delete callback that does nothing. Only a marked clip stops.
  - A clip that was on the body before, a clip a task here took over, its walk and all other animations stay. A copy handed to a third player goes on as that one's copy.
  - Not covered: another mod that blends the same clip on the same ped and sets no callback. It gets the client's association, mark included. The game's own tasks all set one.
  - Not covered either: a clip that was there before the replay is not stopped, even if only the replay kept it going.
  - An older client still lets the clip run out.
- `Peds.cpp` detour `0x5E4A00` `SetMoveAnim`: only for copies with a full-body action. The sip is partial.

### Existing client detours on these paths

None is new, and the mod adds none at these addresses. The bytes in the file are the game's own; in the running game the client's jump is expected there.

| Address | Function, first bytes in the file | Hooked in | Matters here |
|---|---|---|---|
| `0x464790` | `CRunningScript::GetPointerToScriptVariable`, `8B 41 14 83 EC 08` | `Missions.cpp` | Not used: the mod runs no script commands. A later version that creates an object by script command goes through it. It returns a dummy only where the game had none. |
| `0x4CF190` | `CAnimBlendClumpData::ForAllFrames`, `56 8B F1 8B 46 08` | `Patches.cpp` | **Yes, every frame of the clip.** The hook acts only if all of a ped's animations ended in one update. The sip lies over the idle one, so that is not expected. |
| `0x611FC0` | `CPopulation::ManagePed`, `51 56 8B 74 24 0C` | `Population.cpp` | **Yes.** It can hand the walker to a nearer player over 60 m away, or keep it. The old owner's ped is then deleted during a sip; the mod sees a lost ped. Not tried. |
| `0x615DC0` | `CPopulation::ManageObject`, `51 56 8B 74 24 0C` | `Patches.cpp` | It never deletes a can: type 6 (jump table at `0x59F13C`). |
| `0x5A1910` | `CObject::DeleteAllMissionObjects`, `51 53 8B 1D 9C 44 B7 00` | `Patches.cpp` | It runs on a load. The mod waits for the end of the load and then finds its can gone. |

### Not tested: load order and shutdown

- **Load order.** Not run: another gameplay mod that also takes the call at `0x53E981`, and this file renamed so that it loads first or last. Not run either: another byte than `E8` there, another game version, and a client without the ambient API. By the code, the first two of these leave the mod off with a line in its log. Without the API every start is refused.
- **Hot reload** (development). `HotReloadShutdown` and a change to `Enabled=0` both call `Sip::Cancel` on the game thread: it ends our own task, never another, and removes the can. The act `switched-off` makes the same call in the game. A real reload during a sip has not been run.
- **A player leaves or starts over during a sip.** The sip ends and the can goes. Tested without the game only.

### Not supported

- **Switching the released file off during the game.** It reads its INI once, when it loads.
- **`FreeLibrary` on the released file.** Its call at `0x53E981` is never restored, so the game would crash. Only the copy the hot reload host loads can go.
- **Unloading while a world loads.** `Cancel` touches nothing then. The load removes the can.
- **Moving a sip to another player.** A hand-over ends it.

### Known conflicts

- **Ped Robbery** (on by default) gives civilians tasks and can ask for their ownership. There is no shared claim. The sip notices a foreign task or owner on the next tick and lets go. Not tried with both mods running.
- **Another mod writing slot 1 directly** without looking would delete our task. The sip then ends as replaced.
- **Third-party plugins** (SilentPatch, Mod Loader, limit adjusters) that patch these addresses at run time are not covered: the test copies hold only the client and this mod.
