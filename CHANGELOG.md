# Changelog

## 0.3.0

- Add a centred fullscreen map: press M to enlarge the minimap, and M again to restore it. The game keeps running.
- Replace Map zoom with Viewing distance, giving the same world coverage in different regions. Default: 14,400; smaller values zoom in.
- Reduce texture metadata reads and history collection when Extended troubleshooting is off, while keeping draw and cache guards active.
- Keep diagnostics opt-in, with automatic incident reporting for protection failures.
- This remains a beta; the historical crashes are not yet confirmed fixed.

## 0.2.4

- Improve troubleshooting reliability by briefly waiting for the diagnostic recorder instead of immediately dropping observations when it is busy.
- Keep a limited wait budget and fall back safely if the recorder remains busy.
- Improve texture-incident reports with current binding details and counters for missed lifecycle observations. Uncertain incidents still request the game log.
- No new minimap settings or changes to texture-cache behavior. Extended troubleshooting remains off by default.
- The reported crashes are not yet confirmed fixed; this remains a beta for longer testing.

## 0.2.3

- Increase native map texture-reference capacity and leave canvas cleanup to the game.
- Show Pokemon on other terrain levels when Show all Pokemon is enabled.
- Improve opt-in diagnostics for texture lifetimes, cache resets and copied drawing commands, with bounded history and protected map-view records.
- Remove obsolete private-cache code and duplicate investigation tracing.
- The reported crashes are not yet confirmed fixed; this remains a beta for longer testing.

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
