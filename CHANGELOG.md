# Changelog

## 0.1.1

- Remove the macOS build; the combined package now supports Windows x64 and Linux x64.

- Fix intermittent icon flickering during gameplay, including split-screen and Link Play.
- Link Play tested on Pokopia Native 1.6.7 on Windows, including the other player's marker.

## 0.1.0

First public tester package, named **Minimap** and credited to **John**.

- Keep the native minimap visible outdoors and initialize it automatically.
- Show the localized region name without opening the menu first.
- Configure size, top-right/bottom-left corner and optional manual adjustment.
- Scale map geometry, marker positions, icons and player cone together.
- Place both minimap drawing layers behind ordinary game hints.
- Restore native menu transforms and drawing priorities.
- Offer an optional troubleshooting shortcut, off by default.
- Support Modtopia API 0.6, including the 0.6.2 loader and newer 0.x hosts.
- Provide one package for Windows x64, Linux x64 and macOS Apple Silicon.

Windows feature behavior was confirmed on Recompia 0.18.0 and Pokopia Native
1.6.7 with the preceding development candidate. Linux/macOS gameplay validation
and a smoke test of the renamed package are requested from testers.

The public package ID is now `minimap`. Remove the development package with ID
`minimap_diagnostics` before enabling it.
