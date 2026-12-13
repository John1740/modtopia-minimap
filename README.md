# Minimap

A Pokopia map mod for Modtopia.

This mod adds a player-centred minimap to the HUD and a full map you can open
while the game keeps running. Both can show the game's own map or a detailed
**block-by-block map** drawn from the island's terrain, buildings and objects,
which updates as you build. The minimap's position, size and viewing distance can be
configured, it can be toggled on and off (default: F9), and the map can also show
the position of all Pokemon (default: off).

The minimap's terrain can be the game's own map or the block-by-block map
(setting **Minimap terrain**):

| Native | Block-by-block |
| --- | --- |
| ![Minimap in the top-right corner showing the game's own map](docs/images/minimap-gameplay.png) | ![Minimap in the top-right corner showing the block-by-block map](docs/images/terrain-minimap-gameplay.png) |

## Download and compatibility

Get Minimap from [Releases](https://github.com/John1740/modtopia-minimap/releases).
This is a beta intended for testing.

| Platform | Status |
| --- | --- |
| Windows x64 | Block-by-block map and full map tested on Pokopia Native and Recompia |
| Linux x64 | Block-by-block map and full map tested on Recompia |

Link Play was tested in earlier releases on Pokopia Native on Windows; this beta needs retesting.
Please report what works and what does not on your setup.

Requires **Modtopia >=0.6.2 and <1.0.0** and **Pokopia 3.0.0 or 2.0.1**.
Hosts without Modtopia cannot load this native plugin.

**Recompia on 3.0.0:** use Recompia **0.25.4 or newer**. Older versions build the
mod's hooks for 2.0.1, so the minimap stays off. *Show all Pokemon* and
*Open full map with L + R* are missing from Recompia's in-game Settings page
because of a Recompia bug; change them in the launcher's Mods page.

**Linux with comma-decimal locales:** use Recompia **0.23.0 or newer**, which fixes
decimal settings failing to load or save correctly.

## Install

1. Download the `.pkmod` from [Releases](https://github.com/John1740/modtopia-minimap/releases).
2. Put it in your Pokopia host's `mods` folder, or import it through the mod manager if supported.
3. Enable and approve the mod in the host's mod manager, then launch the game.
   The host may update its generated game code to include the required hooks.

**Beta testing:** previous crashes with Show all Pokemon are not yet confirmed fixed.
If a warning appears,
send me the current game log before restarting. For crashes, also include the crash
report. Enable Extended troubleshooting log when testing to collect more detail;
it is off by default.

## Full map

Press **M**, or **L + R** together on a controller, while outdoors to open the full map;
press M again (or B) to close it. The game keeps running.
Pan with the D-pad or the right stick (on Recompia also the arrow keys, which are
bound to the right stick); while the map is open they don't turn the camera, but the
mouse still does.

| Whole island (Fit map) | Zoomed in |
| --- | --- |
| ![Full map showing the whole island, with the controls guide on the right](docs/images/full-map.png) | ![Full map zoomed in around the player, with the controls guide on the right](docs/images/full-map-zoomed.png) |


## Block-by-block map

The block-by-block map is drawn from the island itself. Placing or removing blocks and objects updates the map within a few frames.

On the first start the mod builds its map artwork from your local game files (the
RomFS your host is set up with) in the background; this takes a few seconds, and the
full map opens once it is ready. The artwork is kept in a cache folder so later starts
are fast, and it is rebuilt automatically when an update changes it (older versions
are removed):

- Windows: `%LOCALAPPDATA%\Modtopia\minimap\assets`
- Linux: `$XDG_CACHE_HOME/modtopia/minimap/assets` (or `~/.cache/modtopia/minimap/assets`)

You can delete this folder at any time; it is rebuilt on the next start. Set *Minimap terrain* to *Native* to use the game's own picture on the minimap.

## Settings

Your settings carry over from earlier versions. Settings that no longer exist (the
0.3.0 fullscreen and zoom shortcuts) are dropped; M now opens the full map. To go back
to all defaults, close the game and delete `minimap.toml` from your host's `config`
folder.

| Setting | Behavior |
| --- | --- |
| Enable minimap | Show or hide the gameplay minimap |
| Minimap size (%) | 25-150%; default 60%, with 100% as the original map size |
| Show all Pokemon | Off by default; also show Pokemon without an active request, including other terrain levels |
| Minimap viewing distance | 8,400-25,200; default 10,000. Smaller values zoom in |
| Minimap terrain | Block-by-block (default) or Native, the game's own map picture |
| Minimap corner | Top right (default) or bottom left|
| Fine-tune position | Off by default; enables the two adjustments below |
| Horizontal adjustment | Moves relative to the selected corner; positive is right |
| Vertical adjustment | Moves relative to the selected corner; positive is down |
| Toggle minimap | Configurable shortcut, F9 by default; changes visibility for this session |
| Enable full map | On by default; open the full map with M, independent of the minimap setting |
| Open full map with L + R | On by default; also open the full map with L and R together |
| Extended troubleshooting log | Off by default; records additional details periodically to help investigate crashes |
| Enable troubleshooting shortcut | Off by default; enable when reporting a problem |
| Troubleshooting shortcut | F8 by default; writes a short status report to the host log |

## Network and game content

The mod makes **no network requests**, uploads no data and contains no telemetry.
It reads and writes validated game memory through Modtopia and calls existing
game functions to display the minimap. For the block-by-block map it reads your local
game files (read-only) and writes one artwork cache file, about 5 MB, to the cache
folder above. Normal load/toggle/error messages, rejection warnings and
optional troubleshooting output go to the host's existing log. The mod creates
no profiling dumps or separate diagnostic files. Extended logging is off by default.
When enabled, it writes periodic settings, player-position and rendering details
to the existing game log. If the mod detects a rejected draw, an unexpected runtime issue or a detailed
diagnostic incident, a notification asks you to manually share the log. Core warnings
remain active with extended logging off. Notifications need host support. Nothing is uploaded automatically. Review logs for
personal information before sharing them.

## Build from source

Requires Python 3.12+ and a complete **Zig 0.17.0** toolchain. The MIT Modtopia
SDK is vendored with its license and [provenance](vendor/modtopia/UPSTREAM.json).
Compilation needs no game files, emulator installation, private research or
network access once the compiler is installed.

With Zig on PATH:

```sh
python build.py
```

Or provide `--zig /path/to/zig`. To download the pinned official compiler first,
run `python scripts/fetch_zig.py`; it prints the executable path after verifying
the published archive checksum. This optional setup step accesses ziglang.org.

This builds both binaries and creates one `.pkmod` with its checksum in
`dist/<version>/`. Tests run for the operating system you are building on;
other platforms need their own testing.

GitHub Actions builds and tests each platform on its corresponding OS, then
combines them into one package. Pushing a matching version tag creates a release.
See [CONTRIBUTING.md](CONTRIBUTING.md) for the release procedure.

## License

Copyright (c) 2026 John. Original mod code is available under the
[MIT license](LICENSE). The vendored Modtopia SDK retains its separate MIT notice;
its license is also included in every package. Texture block decoding uses
[bcdec](https://github.com/iOrange/bcdec) by Sergii Kudlai under the
[MIT license](licenses/bcdec-LICENSE.txt), also included in every package.

## Acknowledgements

[Pokopia Editor](https://github.com/cycalo/Pokopia-Editor) by cycalo inspired the block-by-block map, and it and [PokoHex](https://github.com/berichan/PokoHex) by berichan were used as research references during development.

## AI disclosure

This project relied heavily on AI tools for coding, debugging, and refactoring.
A substantial portion of the code was generated or revised with AI assistance.
