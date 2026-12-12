# Development and releases

The repository is standalone C source plus the MIT Modtopia SDK. No game dump or
private diagnostics source is needed to compile it or run synthetic tests.

- `src/mod.c`: Modtopia entry point, hook registration, configurable shortcuts.
- `src/overlay.c`: minimap lifecycle, native transforms, marker adjustments,
  localized label and drawing-priority ownership/restoration.
- `src/native_cache.c`: canvas-owned native texture-reference storage and capacity cutoff.
- `src/canvas.c`: observed native registration lifecycle; the mod never closes canvases.
- `src/combined.c`: opt-in bounded lifetime, reset and copied-command diagnostics.
- `src/events.c`: small adapter for the native boundaries used by the recorder.
- `src/support.c`: automatic runtime reports and rate-limited log-request notifications.
- `src/levels.c`: scoped cross-level Pokemon visibility.
- `src/triage.c`: optional beta troubleshooting with bounded sampling and rate-limited output to the host log.
- `src/terrain_region.c`: reads the region's blocks and objects from game memory and
  follows edits; `src/live_render.c` draws the block-by-block map from them.
- `src/snapshot.c`: render thread, HUD reduction and texture upload for the captured map.
- `src/atlas_build.c`, `src/pkreader.c`, `src/pkicons.c`, `src/atlas_inflate.c`:
  build the map artwork (tiles, icons, top views) from the local RomFS;
  `src/atlas_io.c` finds the RomFS and keeps the artwork cache.
- `src/map_guide.c`, `src/map_controls.h`: full-map controls and the button guide.
- `tests/test_host.c`: synthetic host and fake game-memory scenarios; loads the
  actual native plugin using the platform's library loader.
- `build.py`: compiler invocation, SDK checksum verification, settings-history check,
  native tests and the explicit seven-file package allowlist.
- `tests/settings_history.toml`: every setting key any release has shipped.
- `scripts/toolchain.json`: official Zig 0.17.0 download URLs and SHA-256 hashes.
- `.github/workflows/build.yml`: native Windows/Linux builds and releases.

Run `python build.py` to compile both platforms and create one `.pkmod`
in `dist/<version>/`. Native tests run for the matching host; cross-compiled
libraries still require native and gameplay testing on their own OS.

While `RECOMPIA_HOOK_PLAN_WORKAROUND` in `build.py` is on, the packaged
`mod.toml` carries the 3.0.0 hook entries under `hooks."2.0.1"` too, because
Recompia's launcher plans mod hooks for 2.0.1 on every game. Such a package
needs game 3.0.0, so its file name ends in `-pokopia-3.0.0` and its description
starts with a note saying so. The `mod.toml` in the repository keeps the real
2.0.1 entries.

For CI, `python build.py --target <target>` only compiles/tests that target and
writes its binary plus validation report under `build/<target>/`. It does not
produce a separate package. After collecting both target directories,
`python build.py --package-only --require-native-tests` validates their source
and binary hashes, requires matching versions/toolchains and passing native
tests, and combines them into one package. Omit `--require-native-tests` for a
local cross-build whose other OS tests have not run yet.

The synthetic harness covers transforms, player-follow zoom, UV guards, marker sizes and offsets, HUD order,
menu restoration, indoor/outdoor state, titles, ownership/failure guards, optional
status output and API 0.6/0.7 table compatibility. The block-by-block renderer, atlas
and full map need the game and are covered by gameplay testing only.

## Updates must not break saved data

- **Settings.** Players keep `config/minimap.toml` across updates. The host drops keys
  that no longer exist and clamps numbers to the new range, but a saved value of the
  wrong type, or a choice that no longer exists, produces a host warning (some
  launchers stop the game on it). Never change a released key's type, never remove
  or rename one of its choices, and never reuse a removed key; give a changed setting
  a new key instead. Add new keys to `tests/settings_history.toml`; `build.py` refuses
  a manifest that breaks these rules.
- **Map artwork cache.** Whenever `atlas_build.c` draws anything differently, bump the
  number in `ATLAS_CACHE_FILE` (`src/atlas_io.c`). The new build then writes a new
  cache file and removes the older ones in the same folder.

Keep changes specific to the mod. Never commit game dumps, assets, generated game
code, saves, credentials, private research or build output. Update the game build
checks and hook declarations deliberately if adding game-version support.

## Publish a release

1. Update `version` in `mod.toml` and the release notes in `CHANGELOG.md`.
2. Run the native build/tests and review the diff. Confirm supported Windows
   gameplay behavior; keep other OS gameplay status explicit until testers confirm it.
3. Commit and push the source to `main`. Review the two GitHub Actions build jobs.
4. Create and push a matching tag, for example `v0.1.0`.
5. The tag workflow verifies the version, runs both native builds/tests,
   combines their binaries into one `.pkmod`, and creates a GitHub release, marked
   as the latest, with that package and its checksum. It publishes only when all
   build jobs pass.

The Modtopia hub follows the latest release that is not a pre-release (checked
every hour), so a tagged release reaches the hub and Recompia's mod list by itself.
The version and filename do not need a beta suffix; the README and changelog say
it is a beta. For a tester-only build, mark its release as a pre-release by hand.

Use a new version/tag for code changes; do not replace an existing release's binaries.
The original SDK copyright/license must remain in source and packages.
