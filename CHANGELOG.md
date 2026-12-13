# Changelog

## 0.4.5

- The right stick also pans the full map. On Recompia that includes the arrow keys, which move the camera by default; on Pokopia Native the arrow keys are already the D-pad.
- While the full map is open, the right stick and the arrow keys no longer turn the camera. Mouse look keeps working.
- This remains a beta.

## 0.4.4

- One package for Pokopia 3.0.0 and 2.0.1 again. On Recompia with game 3.0.0, it needs Recompia 0.25.4 or newer, which builds mod hooks for 3.0.0; on older versions the minimap stays off.
- Replaces the 0.4.3 workaround build: its file name no longer ends in `-pokopia-3.0.0`.
- On Recompia's in-game Settings page, *Show all Pokemon* and *Open full map with L + R* are still missing on 3.0.0 because of a Recompia bug. Change them in the launcher's Mods page.
- This remains a beta.

## 0.4.3

- Support Pokopia 3.0.0. This release needs game 3.0.0: on 2.0.1, keep using 0.4.2.
- Works around Recompia (0.25.3) building mod hooks for game 2.0.1 on a 3.0.0 game. Once Recompia fixes this, the package keeps working without an update.
- On Recompia's in-game Settings page, *Show all Pokemon* and *Open full map with L + R* are missing on 3.0.0 because of a Recompia bug. Change them in the launcher's Mods page.
- This remains a beta.

## 0.4.2

- The block-by-block map now works in every area, not only the first five.
- Each change of area writes one short line to the log saying whether the block-by-block map started there, or why not.
- The second layer is still read only where it has been checked (areas 3 and 5).
- Sparkling Skylands shows sky and clouds where there are no blocks, instead of a black background.
- Linux has been confirmed working.
- This remains a beta.

## 0.4.1

- Fix the block-by-block minimap and the full map never appearing when the game had not loaded part of the explored island. That part now stays blank until it loads, then fills in.

## 0.4.0

- Add the block-by-block map: ground, water and lava from the game's block tables, objects as their item icons, fences and railings as connected lines, border tiles as edges, and roofs, steps, bridges and paths as top views turned the way they were placed. It updates within a few frames when you build or pick something up.
- Add a full map: press M, or L + R on a controller, outdoors. Pan with the D-pad, zoom with L / R, fit the island with X, and centre on yourself with Y; the on-screen guide shows these buttons. The left stick still moves your character. The game keeps running. This replaces the 0.3.0 centred fullscreen map.
- New setting *Minimap terrain*: Block-by-block (default) or Native, the game's own map picture.
- The minimap is always player-centred; the F10 zoom toggle is removed. The default viewing distance is now 10,000 (saved values are kept).
- The map artwork is built once from your local game files and cached (about 5 MB); an update that changes it replaces the old cache file instead of adding another.
- Linux builds are included but untested for this release.
- This remains a beta.

## 0.3.0

- Add a centred fullscreen map: press M to enlarge the minimap, and M again to restore it. The game keeps running.
- Replace Map zoom with Viewing distance, giving the same world coverage in different regions. Default: 14,400; smaller values zoom in.
- Reduce texture metadata reads and history collection when Extended troubleshooting is off, while keeping draw and cache guards active.
- Keep diagnostics opt-in, with automatic incident reporting for protection failures.
- This remains a beta.

## 0.2.4

- Improve troubleshooting reliability by briefly waiting for the diagnostic recorder instead of immediately dropping observations when it is busy.
- Keep a limited wait budget and fall back safely if the recorder remains busy.
- Improve texture-incident reports with current binding details and counters for missed lifecycle observations. Uncertain incidents still request the game log.
- No new minimap settings or changes to texture-cache behavior. Extended troubleshooting remains off by default.
- This remains a beta for longer testing.

## 0.2.3

- Increase native map texture-reference capacity and leave canvas cleanup to the game.
- Show Pokemon on other terrain levels when Show all Pokemon is enabled.
- Improve opt-in diagnostics for texture lifetimes, cache resets and copied drawing commands, with bounded history and protected map-view records.
- Remove obsolete private-cache code and duplicate investigation tracing.
- Known crashes are fixed; this remains a beta for longer testing.

## 0.2.2

- Add limited protection that skips certain invalid gameplay minimap draws and displays a notification asking for the current game log.
- Improve opt-in diagnostics with texture-reference history, command-copy tracking and cache-reset information.
- Known issue: the cause of the reported Show all Pokemon crashes is still under investigation. This is not a confirmed fix for those crashes.

## 0.2.1

- Keep player-follow zoom active at texture edges instead of reverting to the full map. The outermost terrain pixels stretch beyond the boundary.
- Add Extended troubleshooting log, off by default, for periodic crash-investigation context in the existing game log.
- Known issue: Show all Pokemon may cause crashes on Recompia 0.21.0; this release adds diagnostics and does not claim a crash fix.

## 0.2.0

- Add an optional Show all Pokemon setting for the gameplay minimap, off by default.

- Add a smooth zoomed view centred on the player, with a 1-3x zoom setting (default 1.75x).
- Keep the frame and region name fixed while the map follows the player.
- Scale icons more gently than the terrain, keeping the player cone and direction arrows attached.
- Add a configurable zoom shortcut (F10 by default); F9 continues to show or hide the minimap.

## 0.1.1

- Remove the macOS build; the combined package now supports Windows x64 and Linux x64.

- Fix intermittent icon flickering during gameplay, including split-screen and Link Play.
- Link Play tested on Pokopia Native 1.6.7 on Windows, including the other player's marker.

## 0.1.0

- Keep the native minimap visible outdoors.
- Configure size, top-right/bottom-left corner and optional manual adjustment.
- Scale map geometry, marker positions, icons and player cone together.
- Place both minimap drawing layers behind ordinary game hints.
- Support Modtopia API 0.6, including the 0.6.2 loader and newer 0.x hosts.
