# Discord Rich Presence

`coop.asi` includes built-in Discord Rich Presence over Discord Desktop's local Windows Named Pipe IPC (`\\.\pipe\discord-ipc-0`..`9`) with zero external SDK DLLs.

## What it displays

- **State / Co-op status**:
  - `Hosting Co-op` with live party counter (`1 of 2`, `2 of 4`, etc.)
  - `In Co-op (N players)` when playing as a guest
  - `Single Player` when playing offline
  - `In Main Menu` / `Connecting to Co-op` before entering the world
- **Details / Location & Mission**:
  - Current neighborhood + city (e.g. `Ganton, Los Santos`) from GTA SA's navigation zones
  - `On a Mission - <District>` when on a solo or host story mission
- **Elapsed timer**: Playtime counter since GTA SA started
- **Clickable link button(s)**: Up to 2 URL buttons (defaults to `GitHub / Download` -> `https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack`)

## Discord Application ID

The pack ships with a built-in Application ID (`1582738014659018774` in `coop::discord::kDefaultAppId` in `src/client/features/discord/DiscordPresence.h`), so Rich Presence works out of the box when Discord Desktop is running.

If you want to point at your own Discord application instead:

1. Open [Discord Developer Portal](https://discord.com/developers/applications) and click **New Application**.
2. Name the application what you want shown on profiles (for example, `GTA San Andreas Co-op`).
3. Copy the **Application ID** from **General Information**.
4. Upload an icon under **Rich Presence → Art Assets → Add Image(s)** with the asset key `sa_coop_logo` (Discord can take a few minutes to cache newly uploaded assets).
5. Put the numeric Application ID in either:
   - **All future builds:** update `coop::discord::kDefaultAppId` in `src/client/features/discord/DiscordPresence.h` and rebuild `coop.asi`.
   - **Per-instance override:** set `app_id = <your numeric id>` under `[discord]` in `instance/coop/coop.ini`.

> Only the public numeric Application ID is used. Never put a Bot Token or Client Secret into source code or `coop.ini`.

## Configuration (`coop/coop.ini`)

```ini
[discord]
enabled = 1
app_id =
large_image = sa_coop_logo
button_label = GitHub / Download
button_url = https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack
button2_label =
button2_url =
```

- Toggle in-game via **F9 → Keys → Show activity in Discord** or the chat command `/discord on` / `/discord off`.
- Run `/discord` in chat to check live status (`connected`, `waiting for Discord Desktop`, `app_id not set in coop.ini`, `disabled`, or `app_id rejected by Discord`).
- To add a second button (e.g. a website or Discord invite), fill in `button2_label` (max 32 chars) and `button2_url` (`https://...`). Leave a button's `label` or `url` empty to hide it.
- Note: Discord Desktop shows Rich Presence URL buttons to other users viewing your profile (Discord may hide clicking your own buttons in your self-preview).
