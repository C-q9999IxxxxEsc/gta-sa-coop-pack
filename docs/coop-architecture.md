# How SA:COOP works

Each player runs a full copy of GTA. **The host client runs the story, the server coordinates the session, and each client simulates the entities it owns.** A guest can own the car the host is riding in. To trace a bug, first identify which game made the decision and which game displayed the result.

[Processes](#1-processes) · [Launch](#2-launch) · [Joining](#3-joining-a-world) · [Client frame](#4-one-client-frame) · [Replication](#5-entity-replication) · [Story and saves](#6-story-and-saves) · [Source map](#7-source-map)

## 1. Processes

This is the Windows pack's normal F9 hosting path. The host starts a separate server process and connects to it like any other client. A session supports two to four players, including the host.

```mermaid
flowchart TD
    subgraph HostPC["Host PC"]
        H["gta_sa.exe + coop.asi<br/>Host player and story"]
        S["coop-server.exe<br/>Session, saves and relay"]
        D[("Server data<br/>World and profiles")]
        H -->|Starts| S
        H <-->|ENet over loopback| S
        S <-->|Read and write| D
    end
    subgraph Partners["Other PCs"]
        A["GTA + coop.asi<br/>Guest A"]
        B["GTA + coop.asi<br/>Other guests"]
    end
    S <-->|ENet over UDP, TCP or ZeroTier| A
    S <-->|ENet over UDP, TCP or ZeroTier| B
```

The [server](../src/server/app/server/Server.cpp) assigns player IDs, handles joins, chat and world transfers, and relays game messages. GTA physics, AI and mission scripts run on clients. ENet datagrams normally go over UDP. For a guest that UDP does not reach, the server also opens a TCP gate on the game port and a built-in ZeroTier node, and both carry the same datagrams. An invite code, direct LAN address, those gates or an optional TURN relay change [how a guest reaches the server](../src/server/features/internet/Internet.h), not which game owns an NPC.

## 2. Launch

```mermaid
flowchart TD
    Launch["Play-Coop.cmd<br/>Launcher.ps1"] --> Instance["Instance.ps1<br/>Prepare or reuse instance"]
    GTA["Base GTA 1.0 US<br/>Binaries and assets"] --> Instance
    Pack["Pack payload, selected mods<br/>and local-mods"] --> Instance
    Instance --> Play["Start instance/gta_sa.exe"]
    Dev["Play-Modpack.cmd<br/>Use existing instance"] --> Play
    Play --> Loader["vorbisFile.dll<br/>ASI loader"]
    Loader --> Client["coop.asi<br/>Core initialization"]
    Loader --> Mods["Optional ASIs<br/>Fair Police, Pigeons, etc."]
    Client --> Menu["F9 or auto-connect"]
    Menu -->|Host| Start["Start local server<br/>and connect"]
    Menu -->|Join| Connect["Connect to existing server"]
```

The [launcher](../modpack/launcher/README.md) links large asset folders into `instance/` and layers selected files there. The [loader](../src/loader/app/entry/main.cpp) forwards audio calls to `vorbisHooked.dll` and loads ASIs from the game root, then `scripts/`. [build.py](../tools/build.py) produces the client as `coop.dll`; deployment names it `coop.asi`.

For a development instance, start `Play-Modpack.cmd` directly after deploying. `Play-Coop.cmd` can rebuild the instance from the packaged payload.

## 3. Joining a world

An accepted connection means the guest is online. It still needs a playable world. This sequence shows a PC guest joining a host who has loaded a save.

```mermaid
sequenceDiagram
    participant H as Host client
    participant S as Server
    participant G as Guest client
    H->>S: C_HELLO with host token
    S-->>H: S_WELCOME with host role
    H->>S: Report in-game status
    G->>S: C_HELLO
    S-->>G: S_WELCOME and S_PROFILE
    S-->>H: S_PLAYER_JOIN
    G->>S: C_WORLD_REQUEST
    S->>H: S_WORLD_WANTED
    alt Fresh snapshot possible
        H->>S: C_WORLD_BEGIN, chunks, END
        S->>S: Check size and CRC, store world
    else Host cannot snapshot now
        H->>S: C_WORLD_KEEP
        Note over S,G: Use stored world if available, otherwise wait
    end
    S-->>G: S_WORLD_BEGIN, chunks, END
    G->>G: Validate and load partner_world.b
    G->>S: G_RESYNC when playable
    S-->>H: Relay G_RESYNC
    H->>S: Reannounce vehicles, then NPCs
    S-->>G: Relay entity announcements
    Note over G: Progress applies the guest profile<br/>after the world loads
```

[Flow.cpp](../src/client/entities/session/Flow.cpp) coordinates loading. [Session.cpp](../src/client/shared/api/net-session/Session.cpp) handles the handshake and reassembles chunks. [Server::RequestWorld](../src/server/app/server/Server.cpp) also handles hosts still in the menu and new-game prologues. A guest that received a stale snapshot can receive a newer one later. **The snapshot initializes the world; live packets keep it moving.**

## 4. One client frame

```mermaid
flowchart TD
    subgraph Worker["Network thread"]
        Net["NetClient<br/>ENet send and receive"]
    end
    subgraph Thread["Game thread"]
        Session["CommonFrame<br/>Session::Update polls inbox"]
        Session -->|Service message| Flow["Session and world callbacks"]
        Session -->|Relayed message| Handlers["Registered game handlers"]
        Flow --> Update["flow::Update"]
        Handlers --> Update
        Update --> Pre["OnPreProcess<br/>Apply remote state"]
        Pre --> GTA["CGame::Process<br/>Scripts, physics and AI"]
        GTA --> Post["OnPostProcess<br/>Observe changes and capture state"]
    end
    Net -->|Incoming queue| Session
    Post -->|Outgoing queue| Net
```

[Core.cpp](../src/client/app/core/Core.cpp) calls registered [modules](../src/client/shared/lib/core/Core.h) on the game thread. The diagram shows a typical state update; handlers and other callbacks can also enqueue sends. [NetClient](../src/client/shared/api/net-client/NetClient.h) moves packet bytes on its own thread. HUD rendering uses a separate `OnRender` callback. The menu can process connection and loading events without running the gameplay frame.

`OnSessionStart` and `OnSessionEnd` describe a connection. `OnGameStarted` and `OnGameShutdown` describe a loaded world. A player can reload while connected, so a saved GTA handle is not proof that the same entity still exists.

## 5. Entity replication

A **mirror** is one client's local representation of an entity simulated by another client. The diagram follows a guest-owned vehicle visible to the host. NPCs use the same owner/mirror distinction with `G_PED_*` messages.

```mermaid
sequenceDiagram
    participant G as Guest client
    participant S as Server
    participant H as Host client
    Note over G,H: Guest owns car, host sees mirror
    G->>S: G_VEH_CREATE with network ID
    S-->>H: Relay with guest ID
    H->>H: Resolve or create local vehicle
    loop While streamed and guest-owned
        G->>G: Simulate and capture state
        G->>S: G_VEH_SYNC
        S-->>H: Forward state
        H->>H: ApplyMirror before GTA processes
    end
    opt Host takes the driver seat and ownership
        H->>S: G_VEH_OWNER
        S-->>G: Relay owner change
        H->>S: Publish new owner state
        S-->>G: Guest now follows the host
    end
```

Use the **owner and network ID** to match records across clients. A local pool handle or pointer is meaningful only in its own GTA process. Ownership can change, and a handover may introduce a new ID. [Vehicles](../src/client/entities/vehicle/Vehicles.cpp) and [Peds](../src/client/entities/ped/Peds.cpp) handle streaming, ownership changes and removal. [Players](../src/client/entities/player/Players.cpp) tracks remote players separately by peer ID, including on-foot, driver and passenger states.

### What travels over the wire?

In [protocol 68](../src/common/config/version/Version.h), message IDs below 64 are service messages. For game IDs from 64 onward the server adds the sender: `[id, payload]` becomes `[id, sender, payload]`. The receiving session dispatches by message ID. The server skips state updates for clients still loading and filters radio audio by recipient.

| [ENet channel](../src/common/api/protocol/Protocol.h) | Delivery | Examples |
|---|---|---|
| 0 · `CH_RELIABLE` | Reliable, ordered | Entity creation, ownership, mission events |
| 1 · `CH_STATE` | Unreliable, sequenced | Positions and changing player, ped and vehicle state |
| 2 · `CH_VOICE` | Unreliable | Voice frames |
| 3 · `CH_BULK` | Reliable, ordered | World save transfers |

## 6. Story and saves

```mermaid
flowchart TD
    Host["Host's GTA"] --> Story["Host runs story scripts"]
    Story --> Events["Mission events<br/>Markers, text, cutscenes"]
    Story --> Entities["Mission NPCs and cars<br/>Normal entity sync"]
    Events --> Relay["Server relay"]
    Entities --> Relay
    Relay --> Partner["Guest's live game"]
    Host --> Snapshot["World snapshot"]
    Snapshot --> Store[("Server world cache")]
    Store --> Load["Guest loads world"]
    Profile[("Guest profile<br/>per host game")] -->|Apply personal progress| Load
    Load --> Partner
    Partner -->|Save personal changes| Profile
```

[Story missions](../src/client/features/story/missions/Missions.cpp) run in the host's game. Guests see synchronized effects and can participate without starting a second copy of the story script. [Time and weather](../src/client/features/time-weather/World.cpp) also follow the host. [Side activities](../src/client/features/story/jobs/) can have their own leader.

The host progresses in its own GTA save. [Progress.cpp](../src/client/features/progress/Progress.cpp) keeps guest money, appearance and personal stats separate from world progress. The server stores guest profiles by player and host game. Starting a new game and returning to an older save can therefore select different profiles.

## 7. Source map

```mermaid
flowchart TD
    App["src/client/app<br/>Startup, hooks and frame loop"]
    Pages["pages and widgets<br/>Menus and overlays"]
    Features["features<br/>Story, progress, voice and world"]
    Entities["entities<br/>Players, NPCs, vehicles and session flow"]
    Shared["shared<br/>Game API, networking and UI"]
    Common["src/common<br/>Protocol, buffers and utilities"]
    Server["src/server<br/>Service handlers and relay"]
    Mods["modpack/mods<br/>Optional plugins"]
    App --> Pages --> Features --> Entities --> Shared
    Shared --> Common
    Server --> Common
    Mods -.->|Exported client APIs| Shared
```

Solid arrows show typical source dependencies. Layers can skip lower steps. The dotted arrow shows how a separate ASI can use client functionality at runtime: for example, Fair Police binds the [ambient ped API](../src/client/shared/api/AmbientPedApi.h) and sends tagged `G_MOD_DATA` messages through [Session.cpp](../src/client/shared/api/net-session/Session.cpp).

| If the problem is… | Start here | First distinction to check |
|---|---|---|
| Wrong files loaded | [Instance.ps1](../modpack/launcher/Instance.ps1), [ASI loader](../src/loader/app/entry/main.cpp) | Selected payload vs. files in the running instance |
| Cannot join or stuck loading | [Flow](../src/client/entities/session/Flow.cpp), [Session](../src/client/shared/api/net-session/Session.cpp), [Server](../src/server/app/server/Server.cpp) | Transport connected, handshake accepted, or world playable? |
| NPC or car behaves differently on two PCs | [Peds](../src/client/entities/ped/Peds.cpp), [Vehicles](../src/client/entities/vehicle/Vehicles.cpp), [Damage](../src/client/features/damage/Damage.cpp) | Wrong on owner, or only on mirror? |
| Missing mission UI or progress | [Story](../src/client/features/story/), [host variables](../src/client/features/host-vars/), [Progress](../src/client/features/progress/Progress.cpp) | Host script event, world snapshot, or guest profile? |
| Menus, chat, voice or radio | [Pages](../src/client/pages/), [shared UI](../src/client/shared/ui/), [voice](../src/client/features/voice/), [radio](../src/client/features/radio/) | Local input and rendering vs. network delivery |
| Optional mod behavior | [Mods](../modpack/mods/), [ambient ped API](../src/client/shared/api/AmbientPedApi.h), [mod packet callbacks](../src/client/shared/api/net-session/Session.cpp) | Mod decision, owner-side action, or mirror playback? |

The [source dependency rules](../tools/fsd_check.py) run from `app` through `pages`, `widgets`, `features`, `entities` and `shared`. These are **include rules**, not frame order. [src/common](../src/common/) contains the shared protocol, buffers and utilities. The binaries are built by [tools/build.py](../tools/build.py).

For a worked example, follow the [Fair Police test and NPC diagrams](gameplay-test-architecture.md). The live test uses one local host, so it verifies native owner behavior; reproducing a mirror-only bug still requires another client. See [troubleshooting](troubleshooting.md) for what to capture.
