# Changelog

## 0.1.0-alpha.3

- Removed trip recording, its settings and the F6 shortcut. Taking control now always ends the AI session immediately.
- Removed unused code: a traffic predictor that never had input in the game, unread game data and duplicate status copies. Driving is unchanged.
- Shows what the driver sees and plans on the road. F6 switches between the way ahead, its other options, everything it knows about, and nothing.
- Corners faster: up to 70% of each car's own grip (`CorneringGrip`) instead of the same limit for every car (`MaxLateralAccelMps2`, now ignored).
- Rewrote the whole planner in Rust; before, it was C++ and Blood. Driving is unchanged and the ASI is about 20% smaller.

## 0.1.0-alpha.2 — player build

- Moved automated checks, simulated inputs and the hot-reload adapter to the co-op pack. The only public ASI export is the passenger mod interface `SelfDrivingGetApiV1`.
- The ZIP contains the ASI, INI and documentation only. No game executable, assets, loader or third-party plugins are supplied.

## 0.1.0-alpha.1 — local preview

- Combined the driver-seat AI, waypoint and mission radar routes, whole-map road tables, closed-road handling and arrival logic in one 32-bit ASI.
- Added local input and GPS hooks for games without SA:COOP. Compatible co-op clients retain control of vehicle ownership and route drawing.
- Added independent radar and waypoint auto-clear settings, an executable checker, conflict tests and a player ZIP build.
- Known limitations: fixed 1.0 US layout, no standalone NPC ride service, possible collisions and failure to arrive in difficult traffic. This is not a stable release.
