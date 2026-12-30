# SelfDriving compatibility contract — 0.1.0-alpha.3

## Supported target

Classic **GTA San Andreas 1.0 US**, Windows x86, SSE2 and Universal CRT. The reference `gta_sa.exe` is 14,383,616 bytes, SHA-256 `a559aa772fd136379155efa71f00c47aad34bbfeae6196b0fe1047d0645cbd26`. `tools/check_game.py` reads and checks the file and stock sites offline. It cannot detect other plugins' runtime changes.

Runtime checks are narrower: image base `0x400000`, entry RVA `0x424570`, image size `0x1177000`, DWORD `0x94BF` at `0x82457C`, then site checks below. A matching signature is not certification of a modified executable. No support claimed for EU, 1.01, Steam/Rockstar re-releases, Definitive Edition, mobile, SA-MP, MTA or other GTA games. Do not use in anti-cheat clients.

## Which module owns what?

| At startup | Behavior |
|---|---|
| No SA:COOP | The ASI supplies the GPS, waypoint arrival and local player controls. No network or NPC input hook. |
| Compatible `coop.asi` or `coop.dll` | SelfDriving uses `CoopGetPlayerDriveApiV1` for the driver's seat and `CoopGetVehicleDriveApiV1` for an optional passenger mod. It does **not** install the standalone radar, vtable or steering hooks. GPS features come from that client's version. The integrated pack compiles the same GPS source. |
| Client present but a bridge missing or wrong size/version | Corresponding driver mode unavailable. Never install a second controller around the network owner's back. A mod named SA:COOP alone is not evidence of compatibility. |
| Pack's development hot-reload host | Only the pack's separate development build supports this host. Do not put the player ASI in a hot-reload folder. |

Use the normal module names and load everything before play. The decision is made by the first game tick, not by alphabetical ASI load order. Do not rename, duplicate, inject late or unload the ASI mid-game. Restart after changing mods. The diagnostic log records the selected backend and conflicts.

## ASI hook inventory

Virtual addresses in the reference image. The first two are the only sites shared between standalone and co-op modes.

| Site | Function or instruction | Policy |
|---|---|---|
| `0x53E981` | `Idle` → `CGame::Process` (`0x53BEE0`) | Redirect `E8 rel32`; call previous target first, then tick. |
| `0x53EBE4` | `Idle` → `DebugDisplayTextBuffer` (`0x532260`) | Redirect `E8 rel32`; call previous target first, then draw HUD. |
| `0x58AA2D` | HUD radar tail jump to `CRadar::DrawBlips` (`0x588050`) | Standalone, `DrawGPS=1` only. Require original `E9 1E D6 FF FF`. Draw underneath blips then call the original entry. Skip overlay on mismatch. The pause-map call is untouched. |
| `0x871180`, `0x871838` | `CAutomobile` / `CMonsterTruck` vtable `+0x60`, `ProcessControlInputs` (`0x6AD690`) | Standalone. Both entries must point to `0x6AD690`. Call GTA first, then override only the selected consenting player car. Neither the function entry nor its call at `0x6B4CD4` is rewritten. |
| `0x8713C0`, `0x871588` | `CBike` / `CBmx` vtable `+0x60`, `ProcessControlInputs` (`0x6BE310`) | Standalone. Both entries must point to `0x6BE310`. Call GTA first, then apply the command without the car steering patch. |
| `0x6B2A2E` | `CAutomobile::ProcessControl` steering factor, `fmul [esi+0x494]` | Standalone. Require `D8 8E 94 04 00 00`. Replace with `CALL` + `NOP`. Use factor 1 only for a car whose AI command was just applied; otherwise perform the original multiplication. |

Both Idle sites are checked as a group for direct calls to executable memory. A prior redirect must preserve the calling convention and chain correctly. Other instruction formats disable startup. The car and monster truck slots and steering factor form a separate all-or-nothing group; a conflict disables AI, not the radar. The bike slots are checked separately; a conflict there disables only bike driving. Changes made **after** installation, non-chaining hooks and two mods trying to control the same vehicle are unsupported. No general plugin compatibility detector exists.

With the pack, **client-owned** hooks include `CRadar::DrawBlips` (`0x588050`), `CAutomobile::ProcessControlInputs` (`0x6AD690`), `CBike::ProcessControlInputs` (`0x6BE310`), `CCarCtrl::SteerAICarWithPhysics` (`0x437C20`, NPCs/mirrors), and `0x6B2A2E`. These are not additional patches from SelfDriving. `SelfDrivingGetApiV1` is the game-thread interface for passenger mods; check availability instead of assuming an NPC bridge.

## Other integration points (not hooks)

- Commands set steering (`CVehicle +0x494`), gas (`+0x49C`), brake (`+0x4A0`) and handbrake (`+0x428`, bit 5). Commands older than 250 ms are ignored. Input remappers, handling changes, speed limiters and other driving AIs can change behavior.
- GPS reads `models\gta3.img` and live `ThePaths` (`0x96F050`), road switches, gates, radar traces and the map pin. If road files are absent or loaded areas differ it falls back to loaded nodes. The fallback uses GTA's path-area request/release (`0x450D70` / `0x44DD00`), respecting script requests. A changed `mov ecx, ThePaths` at `0x491483` disables standalone services. Pool/layout-changing limit adjusters and total conversions are not supported.
- Arrival optionally calls `CRadar::ClearBlip` (`0x587CE0`) and clears the local target handle (`0xBA6774`), including on foot. Disable `AutoClearWaypoint` if another script owns the pin. Custom radars may require `DrawGPS=0`; this does not disable internal route planning. Key conflicts are configured in the INI.

## Manual smoke check

Start with a clean supported game plus loader and one copy of SelfDriving. Look for `Standalone: controls installed, radar=1` in `%TEMP%\SelfDriving.log`. Set a distant pin, verify the red route, drive with **I**, tap the brake, restart AI and check it stops. Repeat with the integrated pack: look for `SA:COOP owns GPS and controls: player V1=1, NPC V1=1` and only one route. Check mission and pin routes together, a closed road, save reload and normal manual driving. Treat untested combinations as unknown.
