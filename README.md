# Minimap

A Pokopia minimap mod for Modtopia.

This mod reuses Pokopia's menu map and adds it to the HUD as a minimap.
The minimap's position, size and viewing distance can be configured. Press M to switch to a larger, centred map; the game keeps running. The map can be toggled on and off (default: F9), and you can switch between the player-centred view and the full region map (default: F10). The map can also show the position of all pokemon (default: off).


![Minimap displayed in the top-right corner during gameplay](docs/images/minimap-gameplay.png)

## Download and compatibility

Get Minimap from [Releases](https://github.com/John1740/modtopia-minimap/releases).
This is a beta intended for testing.

| Platform | Status |
| --- | --- |
| Windows x64 | Tested on Recompia and Pokopia Native |
| Linux x64 | Tested on Recompia |

Link Play was tested in earlier releases on Pokopia Native on Windows; this beta needs retesting.

Requires **Modtopia >=0.6.2 and <1.0.0** and the supported **Pokopia 2.0.1**
game build.
Hosts without Modtopia cannot load this native plugin.

**Linux with comma-decimal locales:** use Recompia **0.23.0 or newer**, which fixes
decimal settings failing to load or save correctly.

## Install

1. Download the `.pkmod` from [Releases](https://github.com/John1740/modtopia-minimap/releases).
2. Put it in your Pokopia host's `mods` folder, or import it through the mod manager if supported.
3. Enable and approve the mod in the host's mod manager, then launch the game.
   The host may update its generated game code to include the required hooks.

**Beta testing:** previous crashes with Show all Pokemon are not yet confirmed fixed.
This update improves troubleshooting reliability and error reports. If a warning appears,
send me the current game log before restarting. For crashes, also include the crash
report. Enable Extended troubleshooting log when testing to collect more detail;
it is off by default.

## Settings

Viewing distance replaces the old zoom multiplier and starts at 14,400. F10 still switches between the player-centred view and the full region map.

| Setting | Behavior |
| --- | --- |
| Enable minimap | Show or hide the gameplay minimap |
| Minimap size (%) | 25-150%; default 60%, with 100% as the original map size |
| Show all Pokemon | Off by default; also show Pokemon without an active request, including other terrain levels |
| Viewing distance | 8,400-25,200; default 14,400. Smaller values zoom in |
| Minimap corner | Top right (default) or bottom left|
| Fine-tune position | Off by default; enables the two adjustments below |
| Horizontal adjustment | Moves relative to the selected corner; positive is right |
| Vertical adjustment | Moves relative to the selected corner; positive is down |
| Toggle minimap | Configurable shortcut, F9 by default; changes visibility for this session |
| Toggle fullscreen map | Configurable shortcut, M by default; enlarge the map or restore the minimap |
| Toggle zoom | Configurable shortcut, F10 by default; switches between full and zoomed views |
| Extended troubleshooting log | Off by default; records additional details periodically to help investigate crashes |
| Enable troubleshooting shortcut | Off by default; enable when reporting a problem |
| Troubleshooting shortcut | F8 by default; writes a short status report to the host log |

## Network and game content

The mod makes **no network requests**, uploads no data and contains no telemetry.
It reads and writes validated game memory through Modtopia and calls existing
game functions to display the minimap. Normal load/toggle/error messages, rejection warnings and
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
combines them into one package. Pushing a matching version tag creates a prerelease.
See [CONTRIBUTING.md](CONTRIBUTING.md) for the release procedure.

## License

Copyright (c) 2026 John. Original mod code is available under the
[MIT license](LICENSE). The vendored Modtopia SDK retains its separate MIT notice;
its license is also included in every package.

## AI disclosure

This project relied heavily on AI tools for coding, debugging, and refactoring.
A substantial portion of the code was generated or revised with AI assistance.
