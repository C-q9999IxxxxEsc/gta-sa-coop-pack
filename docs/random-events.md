# Random Events

`RandomEvents.asi` (`modpack/mods/random-events`, off by default) gives free roam small encounters with a choice:
help, exploit or walk away. It is an original mod for this pack. No files, texts, sounds or event designs of other
"random events" mods are used. Voices are GTA SA's own ped speech (`SET_CHAR_SAY_CONTEXT`). Texts are drawn with the
game's own font, in English or Polish (plain ASCII, since GTA's fonts have no Polish letters).

## Playing

Every 90–240 s of free roam (60 s after loading or after a mission), a **?** blip appears 75–150 m away, somewhere the
camera cannot see. The thrown-keys event is the exception: it appears 25–60 m away and may be in sight. When you come
close, a banner names the event and the choices show bottom-right: **Y** / **N** by default, and the horn in a car.
Leaving the event 220 m behind, or after 10 minutes, ends it as ignored. The people are then handed back to the game
(`MARK_CHAR_AS_NO_LONGER_NEEDED` and their wander task restored), so they walk on instead of vanishing in front of you.

| Event | Where you are | Help | Exploit | Other endings |
| --- | --- | --- | --- | --- |
| Hitchhiker | in a car | stop beside them and honk; drive to the green blip; most pay `$150–225` | — | some rob you at the destination, some lead you into two armed men |
| Broken-down car | on foot | pay `$50` for the repair; the driver thanks you and drives off (paid back `$120–180`) | take the car; the driver attacks or runs, sometimes 1 star | — |
| Street fight | on foot | **Y** breaks it up (`$80–120`) | **N** takes a side; beat the other man for a cut | — |
| Running thief | on foot or in a car | catch the thief, **Y** returns the bag to the victim (`$200–300`) | **N** keeps it (`$300–500`, 1 star) | the victim dies: you keep it |
| Gang tax | on foot | **Y** runs the Ballas or Vagos off (they fight with bats) | **N** takes a cut; the victim runs, sometimes 1 star | — |
| Street race | in a car | **Y** races to a flag 260–340 m away; win first for `$500–750` | — | lose, leave your car 10 s or fall 600 m behind |
| Drunk | in a car | **Y** drives them home | — | variant: sick on the way; **N** makes them angry |
| Thrown keys | on foot | a man runs up and throws you keys to a green-blipped car | — | the car is clean, broken, has `$250–700` inside, or is stolen (2 stars) |

Exploiting pays about half again as much as helping, and often costs a wanted level. A wanted player gets no new
event until the stars are gone. Rewards scale with `RewardMultiplier`.

## Configuration (`scripts/RandomEvents.ini`)

`[General]`: `Enabled`, `Language` (`en`/`pl`), `FirstDelay`, `MinInterval`, `MaxInterval`, `TypeCooldown` (seconds
before the same kind comes again, at most 7200), `RewardMultiplier`, `QuestionBlip`, `ShareRewards` and `Debug` (logs
every event to `scripts/RandomEvents.log`). `[Keys]`: `AcceptKey`, `DeclineKey` (A–Z, 0–9, F1–F12, named keys or a hex
code; the two keys cannot be the same). `[Events]`: one `1`/`0` per kind. The mod reloads its INI under DevHotReload.

## Co-op

Each player's game schedules its own events. An event is announced with a mod packet (`CoopSendModPacket`, tag `RNDE`
`0x45444E52`, protocol 1) and runs only on the game of the player nearest to it. A tie goes to the lower peer id. A
player who would start an event within 250 m of another player's live event yields and postpones. When an event ends,
its owner sends the outcome. A partner within 60 m of the spot gets half the reward (`ShareRewards`). Packets are
checked for version, size, type, outcome, finite in-world coordinates and a reward of at most `$100000`. Anything else
is dropped. A peer that leaves takes its events with it, and stale ones expire after 15 minutes.

The event's people and cars must be the same for everyone. The co-op client normally keeps everything another mod's
script creates local (peds in `Peds.cpp` `HookSetCharCreatedBy`, cars in `Patches.cpp` `HookCreateCarForScript`).
This keeps helper entities of other mods off the network. `coop.asi` now exports
`CoopShareScriptEntities(int on)`, a counted scope: inside it, script-created peds and cars are synced like ambient
ones. RandomEvents wraps only its own `CREATE_CHAR` / `CREATE_CAR` calls in it. Other mods see no change.

The **?** uses `ADD_BLIP_FOR_COORD` (`04CE`) with `RADAR_SPRITE_QMARK` (37), a coordinate blip (type 4). It does not
use `ADD_SPRITE_BLIP_FOR_CONTACT_POINT` (`0570`), because co-op treats contact-point blips (type 5) as story mission
starts (`Missions.cpp`). The live test checks the blip's sprite and type.

No event starts while any player is in a mission, saving, in an interior, in a cutscene (widescreen), dead or arrested,
or while the world is reloading. A world reload drops the event without touching handles that are no longer valid.

## Engine use

The mod works through SCM opcodes run by a fake `CRunningScript` (`ProcessOneCommand` `0x469EB0`, out-variables in
the locals at `+0x3C`, condition at `+0xC5`), the same method the other pack mods use. Other addresses come from the
co-op client or other mods of this pack:

| What | Address / offset |
| --- | --- |
| `CGame::Process` call, HUD draw call (standalone hooks) | `0x53E981`, `0x53EBE4` |
| `ThePaths` (nodes `+0x804`, count `+0xFA4`, car nodes `+0x10C4`, node size `0x1C`) | `0x96F050` |
| wander task by ped type, `CTaskManager::SetTask` (slot 3) | `0x673D00`, `0x681AF0` |
| `CPed::Say` | `0x5EFFE0` |
| ground height (`CWorld::FindGroundZFor3DCoord`) | `0x5696C0` |
| `CPed` intelligence, created-by, ped state, health, vehicle, ped type | `+0x47C`, `+0x484`, `+0x530`, `+0x540`, `+0x58C`, `+0x598` |
| `CVehicle` driver, passengers, max passengers, health | `+0x460`, `+0x464`, `+0x488`, `+0x4C0` |
| `CPlayerInfo` money; horn (`CPad` shock button L) | `+0xB8`; `+0x24` |
| `CFont` set scale, colour, edge, proportional, justify, print string | as in `PedRobbery.asi` |

Event spots come from loaded path nodes: road nodes for hitchhikers, broken-down cars and races, pavement nodes for the
rest. Water nodes and nodes the camera can see are skipped. Hitchhiker and drunk destinations are 26 hand-picked
city points 400–1600 m away, with a road node 250–340 m away when none is in range.

## Testing

- `python -m unittest discover -s modpack/tests` (native suite `random_events`): tests for the INI parser, scheduler, rewards, co-op ownership, packet
  codec and that every text is printable ASCII in both languages.
- `python tools/test.py random-events/thief-return --game --save <slot 2 save>` and `random-events/hitchhiker-ride`:
  live runs through `RandomEventsGetTestApiV1` (force an event at a spot, press keys, read the status). They check the
  **?** blip, activation, the choice, the paid ending in `RandomEvents.log` and the release of the event's people.

## Not done yet

From the original idea list: lost tourist, street performer, robbery in progress, deal gone bad, police vs criminal,
shady job, escort request, lost dog, celebrity, street party, crashed helicopter, and NPCs reacting to the player's
reputation. Each is a new `Event` class in `events.cpp`, an `EventType`, an `[Events]` key and texts.
