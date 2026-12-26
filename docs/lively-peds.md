# Lively Peds (`LivelyPeds.asi`)

An experiment: passers-by with something to do. So far it can play one interruptible sip, without a drink in the hand, on a civilian this game owns. Nothing starts by itself. The mod is off by default and not part of a release.

**State:** on 2026-12-26 all eight acts of the [paired test](#test-it) passed in the game, once with the guest and once with the host owning the walkers. The observer in `late-view` joined the clip at 1.4 to 1.5 s. Not tested: many sips in a row, a busy street, a hand-over or a disconnect during a sip, and other gameplay mods beside it.

In Ganton a walker sometimes flees before its sip: civilians dislike gang members (event 37, source model 105, 8 m away). The mod then refuses with `reacting` and leaves the walker alone.

## How a sip runs

```mermaid
stateDiagram-v2
    [*] --> Prepare: debug export
    Prepare --> Stand: eligible and slots 0-2 empty on two ticks,<br/>clip in memory
    Stand --> Drink: standing still
    Drink --> [*]: the clip's own time reached its end
    Prepare --> [*]: not ready in 8 s, walker untouched
    Stand --> [*]: danger, replaced, gone
    Drink --> [*]: danger, replaced, cut, frozen
```

[sip.cpp](../modpack/mods/lively-peds/sip.cpp) decides, [game_sa.cpp](../modpack/mods/lively-peds/game_sa.cpp) touches the game.

- **The walk stays.** Both tasks go into primary slot 1 (the game's temporary reactions). The wander in slot 3 or 4 is never removed, so there is nothing to restore.
- **Two empty ticks first.** The game forgets its last temporary event only on a tick that finds slot 1 empty. Filling it in the same gap could make the game drop later events.
- **Standing before drinking.** The animation's task does not stop a walker, so a stand-still task comes first and the drink replaces it.
- **The clip's clock decides.** A sip counts only if the animation itself reached its end. The time standing, the time in the slot and the clip's time are kept apart. An empty slot can also mean that an event cut the clip.
- **Only our own task is removed.** It is recognised by its address and its pool slot's generation. If something else is in slot 1, the mod lets go.
- **A changed world, owner, ID or a death:** the mod forgets the ped and touches nothing.
- **An ID that comes and goes is no change.** The client takes a walker's network ID back when no other player is near, and gives a new one later. A sip goes on through that. Starting one on a walker without an ID needs `allowUnannounced`.
- **Other players** see the clip through the client's normal pedestrian sync. The mod sends no packets.

`VEND_Drink2_P` (left arm, 3.33 s) is the first choice because it leaves the right arm alone. `VEND_Drink_P` (both arms, 1.33 s) is the comparison. Which one looks better is open.

## Test it

```
python tools/test.py --native lively-peds
python -m unittest modpack.tests.test_lively_evidence
python tools/test.py lively-peds/paired-sip --coop --observer host --timeout 240 --instance dist/lively-peds/instance
python tools/test.py lively-peds/paired-sip --coop --observer guest --timeout 240 --instance dist/lively-peds/instance
```

The first two need no game. The other two start two clients each, with the guest and then the host owning the walkers. [paired-sip.cpp](../tools/gameplay_tests/probe/cases/lively-peds/paired-sip.cpp) plays eight acts per run:

| Act | Shows |
|---|---|
| `drink2-cold` | first use, with the clip's file not yet in memory on either side; wander in slot 4 |
| `drink-released` | the other clip, on a ped a script let go (wander in slot 3) |
| `owner-shot`, `peer-shot` | a real pistol shot by either player during the clip |
| `shot-standing` | a shot before the clip begins |
| `new-order` | another script's task during the clip |
| `early-cut` | the clip's task aborted, and the ped goes on standing |
| `late-view` | the observer comes back in the middle of the clip |

The probe only records. [lively_peds.py](../tools/gameplay_tests/lively_peds.py) recomputes progress, lag, displacement and recovery from the samples of both clients, and lists what could not be tested. Before each act the walker must be calm for 0.7 s. One that reacts to something else is replaced and the row says `disturbed before the sip`; `events` names what it reacted to. Both games run on one PC, so its clock can compare the two clips directly. The game moves a clip on by 60 ms at most in one frame, so the checker counts a longer frame as 60 ms.

## Native access

GTA SA 1.0 US only. **Update this section in the same commit as any change to native access.**

Proof levels: L0 named in the source; L1 bytes checked in the file; L2 disassembly shows the arguments or the use of the offset; L3 seen in the running game with the pack's plugins. The paired probe records the first 8 bytes at each code address (its `native ...` event), which is the check for L3.

### What the mod adds

All on the game thread. Reads happen each tick while a sip is active, calls once per sip unless noted.

| ID | Kind | Location | Purpose | Shared with, and what happens | Proof |
|---|---|---|---|---|---|
| LP-01 | API | `CoopGetAmbientPedApiV1`, version 1: `frame`, `resolve` | identity, owner, world | read only; no claim on a civilian exists | L0 |
| LP-30 | call redirect | `0x53E981`, 4 bytes after `E8` | the mod's tick | client, hot reload host and most mods; each calls the one before it. Not `E8`: the mod stays off and logs it. Never restored, so never unload the DLL | L1 |
| LP-20 | read | `CPed+0x47C` +4: primary slots 0-4, secondary 5-10 | is it free, is it still our task | read only | L2 |
| LP-21 | read | `CPed+0x534` move state, `+0x46C` bit 9, `+0x40` bits 8 and 27 | standing, in the air, in water | read only; water bits not tried | L0 |
| LP-22 | read | `0xB744A8` task pool: objects, generations, size | our task's identity, room for a new one | a limit adjuster may enlarge it: the size is read | L2 |
| LP-23 | read | `0xC0B1E8` script task records, 128 of 20 bytes | is a script's order pending | client, same table | L0 |
| LP-24 | call | `0x61A5A0` `CTask::operator new` | a task of 0x20 or 0x64 bytes | null when the pool is full; 50 are left free | L2 |
| LP-25 | call | `0x62F310` `CTaskSimpleStandStill(int, bool, bool, float)` | stand | - | L2 |
| LP-26 | call | `0x61A990` `CTaskSimpleRunNamedAnim(name, block, flags, blend, time, 4 bools)` | drink; time -1 plays it through, 0 would end it at once | - | L2 |
| LP-27 | **write** by call | `0x681AF0` `CTaskManager::SetTask`, slot 1 | put our task in, take it out | the game's temporary reactions and any mod that sets slot 1. Written only when empty or ours | L2 |
| LP-28 | virtual call | task vtable 2 `GetSubTask`, 4 `GetTaskType`, 6 `MakeAbortable` | what a task is; end ours | - | L2 for types 401 and 203 |
| LP-31 | call | `0x4087E0` `RequestModel`, flag 2 | the `VENDING` file | the client asks the same way for its copies. The flag is shared, so the mod never clears it: the small file stays in memory | L1 |
| LP-32 | read | animation tables, their addresses taken from `0x408A76`, `0x4D39A5`, `0x4CDE57`; count at `0xB4EA30` | find the clip | limit adjusters move them; same method as the client | L1 |
| LP-33 | call | `0x4D15E0`, `0x4D6AB0` first and next animation, `0x53CF30` name key, `0x54FF90` ped of a handle | the clip's own time | read only | L0 |

No inline hook, no patch of game code apart from LP-30, no packet, no script command and no object.

### What it relies on in the client

- `Peds.cpp` `CaptureAnim`, `ApplyMirror`: one action animation per ped goes to the other games, by the names of its file and clip. A stronger or later partial animation takes its place.
- `Peds.cpp` detour `0x5E4A00` `SetMoveAnim`: only for copies with a full-body action. The sip is partial.

### Existing client detours on these paths

None is new, and the mod adds none at these addresses. The bytes in the file are the game's own; in the running game the client's jump is expected there.

| Address | Function, first bytes in the file | Hooked in | Matters here |
|---|---|---|---|
| `0x464790` | `CRunningScript::GetPointerToScriptVariable`, `8B 41 14 83 EC 08` | `Missions.cpp` | Not used: the mod runs no script commands. A later version that creates an object by script command goes through it. It returns a dummy only where the game had none. |
| `0x4CF190` | `CAnimBlendClumpData::ForAllFrames`, `56 8B F1 8B 46 08` | `Patches.cpp` | **Yes, every frame of the clip.** The hook acts only if all of a ped's animations ended in one update. The sip lies over the idle one, so that is not expected. |
| `0x611FC0` | `CPopulation::ManagePed`, `51 56 8B 74 24 0C` | `Population.cpp` | **Yes.** It can hand the walker to a nearer player over 60 m away, or keep it. The old owner's ped is then deleted during a sip; the mod sees a lost ped. Not tried. |
| `0x615DC0` | `CPopulation::ManageObject`, `51 56 8B 74 24 0C` | `Patches.cpp` | Not yet: no object. With a drink in the hand it decides when a loose one goes. |
| `0x5A1910` | `CObject::DeleteAllMissionObjects`, `51 53 8B 1D 9C 44 B7 00` | `Patches.cpp` | Not yet: no object. It runs on a load and frees dead ones first. |

### Known conflicts

- **Ped Robbery** (on by default) gives civilians tasks and can ask for their ownership. There is no shared claim. The sip notices a foreign task or owner on the next tick and lets go. Not tried with both mods running.
- **Another mod writing slot 1 directly** without looking would delete our task. The sip then ends as replaced.
- **Third-party plugins** (SilentPatch, Mod Loader, limit adjusters) that patch these addresses at run time are not covered: the test copies hold only the client and this mod.
