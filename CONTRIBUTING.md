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
- `tests/test_host.c`: synthetic host and fake game-memory scenarios; loads the
  actual native plugin using the platform's library loader.
- `build.py`: compiler invocation, SDK checksum verification, native tests and
  the explicit six-file package allowlist.
- `scripts/toolchain.json`: official Zig 0.17.0 download URLs and SHA-256 hashes.
- `.github/workflows/build.yml`: native Windows/Linux builds and prereleases.

Run `python build.py` to compile both platforms and create one `.pkmod`
in `dist/<version>/`. Native tests run for the matching host; cross-compiled
libraries still require native and gameplay testing on their own OS.

For CI, `python build.py --target <target>` only compiles/tests that target and
writes its binary plus validation report under `build/<target>/`. It does not
produce a separate package. After collecting both target directories,
`python build.py --package-only --require-native-tests` validates their source
and binary hashes, requires matching versions/toolchains and passing native
tests, and combines them into one package. Omit `--require-native-tests` for a
local cross-build whose other OS tests have not run yet.

The synthetic harness covers transforms, player-follow zoom, UV guards, marker sizes and offsets, HUD order,
menu restoration, indoor/outdoor state, titles, ownership/failure guards, optional
status output and API 0.6/0.7 table compatibility. Gameplay testing is separate.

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
   combines their binaries into one `.pkmod`, and creates a GitHub **prerelease**
   with that package and its checksum. It publishes
   only when all build jobs pass. Stable releases remain a separate decision.

The version and filename do not need a beta suffix. Once platform testing passes,
edit the same GitHub release and clear its prerelease flag; no rebuild or new
version is needed. Update the documented platform status when tests are confirmed.

Use a new version/tag for code changes; do not replace an existing release's binaries.
The original SDK copyright/license must remain in source and packages.
