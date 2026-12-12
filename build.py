"""Build Minimap binaries and one multi-platform .pkmod; no game files required."""
import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import struct
import subprocess
import sys
import tomllib
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
# Recompia's launcher (0.25.3, modtopia_ffi.rs GAME_VERSION) plans mod hooks for game 2.0.1 even on a 3.0.0 dump, so its Set up
# only reads hooks."2.0.1". While on, the package's hooks."2.0.1" carry the 3.0.0 entries (mod.toml in the repo keeps the real ones).
# The runtime checks hooks."3.0.0" on a 3.0.0 game, so the package keeps working once Recompia plans for 3.0.0; on a 2.0.1 game the
# mod stops with a hook mismatch, so 2.0.1 players stay on 0.4.2. Recompia 0.25.4 plans for the game's real version (#1299), so it
# is off: the package carries the real entries for both versions (only 0.4.3 was built with it on).
RECOMPIA_HOOK_PLAN_WORKAROUND = False
WORKAROUND_GAME_NOTE = "Needs Pokopia 3.0.0; on 2.0.1 use Minimap 0.4.2. "   # starts the packaged description while the workaround is on
TARGETS = {
    "windows-x64": ("x86_64-windows-gnu", "mod.dll"),
    "linux-x64": ("x86_64-linux-gnu.2.31", "mod.so"),
}


def native_target():
    machine = platform.machine().lower()
    return {("win32", "amd64"): "windows-x64", ("win32", "x86_64"): "windows-x64",
            ("linux", "x86_64"): "linux-x64"}.get((sys.platform, machine))


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def check_binary(binary, target):
    if target == "windows-x64":
        assert binary[:2] == b"MZ"
        pe = struct.unpack_from("<I", binary, 0x3c)[0]
        assert binary[pe:pe+4] == b"PE\0\0" and struct.unpack_from("<H", binary, pe+4)[0] == 0x8664
    elif target == "linux-x64":
        assert binary[:6] == b"\x7fELF\x02\x01" and struct.unpack_from("<H", binary, 18)[0] == 62
    else:
        raise ValueError(f"Unsupported target: {target}")
    assert all(name in binary for name in (b"mod_init", b"modtopia_api_version"))
    assert b"minimap-release-profile.jsonl" not in binary and b"minimap-diagnostics.jsonl" not in binary
    assert b"PokemonDiag" not in binary, "Private Pokemon diagnostics must not ship"
    assert all(x not in binary for x in (b"GuardProfile", b"controlled-one-draw-test", b"toggle-notification", b"Minimap guard test")), "Temporary controls/profiling must not ship"
    for path in (str(ROOT), ROOT.as_posix()):
        assert path.encode() not in binary, "Build directory must not be embedded in the library"


def build_inputs():
    paths = [ROOT / name for name in ("mod.toml", "README.md", "LICENSE", "build.py",
             "tests/test_host.c", "tests/lifetime_perf_test.c", "tests/wait_test.c", "tests/test_native_cache.c", "tests/levels_test.c", "tests/combined_test.c", "tests/support_test.c", "tests/events_test.c", "tests/map_controls_test.c", "scripts/toolchain.json", "vendor/modtopia/UPSTREAM.json",
             "vendor/modtopia/LICENSE", "vendor/modtopia/include/modtopia/modtopia.h",
             "tests/settings_history.toml", "licenses/bcdec-LICENSE.txt")]
    paths += sorted((ROOT / "src").glob("*"))
    return {p.relative_to(ROOT).as_posix(): sha256(p.read_bytes()) for p in paths if p.is_file()}


def check_settings_history(settings):
    """Saved settings must stay loadable: see tests/settings_history.toml."""
    history = tomllib.loads((ROOT / "tests/settings_history.toml").read_text(encoding="utf-8"))["settings"]
    for key, setting in settings.items():
        assert key in history, f"New setting '{key}': add it to tests/settings_history.toml"
        released = history[key]
        assert "removed" not in released, f"'{key}' was removed in {released['removed']}; use a new key"
        assert setting["type"] == released["type"], f"'{key}' changed type; use a new key"
        if released["type"] == "choice":
            missing = [c for c in released["choices"] if c not in setting["choices"]]
            assert not missing, f"'{key}' lost choices {missing}; keep them or use a new key"


def metadata():
    source = (ROOT / "mod.toml").read_bytes()
    mod = tomllib.loads(source.decode())
    assert mod["id"] == "minimap" and mod["name"] == "Minimap" and mod["authors"] == ["John"]
    assert mod["platforms"] == list(TARGETS)
    assert len(mod["hooks"]["2.0.1"]) == 112 and mod["loader"] == ">=0.6.2 <1.0.0"
    # Every game version names the same hook points; game_layout.c holds one table per version.
    assert mod["game"] == ["2.0.1", "3.0.0"] and sorted(mod["hooks"]) == mod["game"]
    assert [(h["name"], h["kind"]) for h in mod["hooks"]["3.0.0"]] == [(h["name"], h["kind"]) for h in mod["hooks"]["2.0.1"]]
    settings = {s["key"]: s for s in mod["settings"]}
    assert settings["map_scale"]["default"] == 60 and settings["map_corner"]["default"] == "Top right"
    assert settings["map_view_distance"]["default"] == 12000 and settings["map_view_distance"]["min"] == 8400 and settings["map_view_distance"]["max"] == 25200
    assert settings["pokemon_markers"]["default"] is False
    assert settings["extended_log"]["default"] is False
    assert settings["minimap_terrain"]["default"] == "Block-by-block"
    assert settings["full_map_enabled"]["default"] is True and settings["full_map_controller_shortcut"]["default"] is True
    check_settings_history(settings)
    assert settings["manual_offset"]["default"] is False and settings["support_status"]["default"] is False
    provenance = json.loads((ROOT / "vendor/modtopia/UPSTREAM.json").read_text())
    for entry in provenance["files"]:
        assert sha256((ROOT / "vendor/modtopia" / entry["file"]).read_bytes()) == entry["sha256"]
    return source, mod


def packaged_manifest(source):
    """The mod.toml that goes into the package: the source, or with RECOMPIA_HOOK_PLAN_WORKAROUND its 2.0.1 hook entries replaced
    by the 3.0.0 ones and WORKAROUND_GAME_NOTE in front of its description (the launcher still lists the mod for 2.0.1).
    Everything else stays byte for byte."""
    if not RECOMPIA_HOOK_PLAN_WORKAROUND:
        return source
    text = source.decode("utf-8")
    first, first_300 = text.index('[[hooks."2.0.1"]]'), text.index('[[hooks."3.0.0"]]')
    tail = re.search(r"\n(?:#[^\n]*\n)+\s*$", text[first:first_300])   # the comment that introduces the 3.0.0 entries
    end_201 = first + (tail.start() + 1 if tail else first_300 - first)
    note = ('# Recompia workaround: its launcher plans mod hooks for game 2.0.1 even on a 3.0.0 game, so the hooks."2.0.1"\n'
            '# entries below are the 3.0.0 ones (build.py RECOMPIA_HOOK_PLAN_WORKAROUND). This package needs game 3.0.0;\n'
            "# on 2.0.1 use Minimap 0.4.2.\n\n")
    copied = re.sub(r'\[\[hooks\."3\.0\.0"\]\]', '[[hooks."2.0.1"]]', text[first_300:])
    head = text[:first].replace('\ndescription = "', '\ndescription = "' + WORKAROUND_GAME_NOTE, 1)
    packaged = (head + note + copied.rstrip() + "\n\n" + text[end_201:]).encode("utf-8")
    before, after = tomllib.loads(text), tomllib.loads(packaged.decode("utf-8"))
    assert after["description"] == WORKAROUND_GAME_NOTE + before["description"]
    assert {k: v for k, v in before.items() if k not in ("hooks", "description")} == \
           {k: v for k, v in after.items() if k not in ("hooks", "description")}
    assert after["hooks"]["2.0.1"] == after["hooks"]["3.0.0"] == before["hooks"]["3.0.0"]
    return packaged


def build_target(zig, target, directory, mod, inputs, skip_tests):
    out = directory / target
    out.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, ZIG_GLOBAL_CACHE_DIR=str(ROOT / "build/zig-global"),
               ZIG_LOCAL_CACHE_DIR=str(ROOT / "build/zig-local"))
    def run(*command):
        subprocess.run([str(x) for x in command], cwd=ROOT, env=env, check=True)
    flags = ["-target", TARGETS[target][0], "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-O2", "-g0", "-s",
             f"-ffile-prefix-map={ROOT}=.", "-Wall", "-Wextra", "-Werror", "-I", ROOT / "vendor/modtopia/include"]
    libraries = ["-lshell32"] if target == "windows-x64" else ["-lm", "-pthread"]
    if target == "linux-x64":
        flags.append("-D_GNU_SOURCE")  # pthread_tryjoin_np for the map worker threads
    binary = out / TARGETS[target][1]
    run(zig, "cc", *flags, "-shared", *sorted((ROOT / "src").glob("*.c")), *libraries, "-o", binary)
    check_binary(binary.read_bytes(), target)
    tested = False
    if not skip_tests and target == native_target():
        test = out / ("test_host.exe" if sys.platform == "win32" else "test_host")
        test_libs = ["-ldl"] if sys.platform == "linux" else []
        run(zig, "cc", *flags, ROOT / "tests/test_host.c", *test_libs, "-o", test)
        for mode in ((), ("newer-host",), ("recompia-build-id",), ("wrong-build",),
                     ("wrong-padding",), ("truncated-build",), ("old-api",), ("old-api-version",),
                     ("missing-api",), ("missing-build",), ("mixed-version",), ("wrong-game",), ("missing-hook",), ("missing-late-hook",),
                     ("pokemon-test",), ("no-notify",), ("lifecycle-replace",),
                     ("lifecycle-loss",), ("lifecycle-partial",), ("lifecycle-decline",),
):
            run(test, binary, out, *mode)
        cache_test = out / ("test_native_cache.exe" if sys.platform == "win32" else "test_native_cache")
        run(zig, "cc", *flags, ROOT / "tests/test_native_cache.c", ROOT / "src/game_layout.c", "-o", cache_test)
        run(cache_test)
        levels_test = out / ("levels_test.exe" if sys.platform == "win32" else "levels_test")
        run(zig, "cc", *flags, ROOT / "tests/levels_test.c", ROOT / "src/levels.c", ROOT / "src/game_layout.c", ROOT / "src/support.c", "-o", levels_test)
        run(levels_test)
        combined_test = out / ("combined_test.exe" if sys.platform == "win32" else "combined_test")
        run(zig, "cc", *flags, ROOT / "tests/combined_test.c", ROOT / "src/game_layout.c", *libraries, "-o", combined_test)
        run(combined_test)
        wait_test = out / ("wait_test.exe" if sys.platform == "win32" else "wait_test")
        run(zig, "cc", *flags, ROOT / "tests/wait_test.c", ROOT / "src/game_layout.c", *libraries, "-o", wait_test)
        run(wait_test)
        lifetime_perf_test = out / ("lifetime_perf_test.exe" if sys.platform == "win32" else "lifetime_perf_test")
        run(zig, "cc", *flags, ROOT / "tests/lifetime_perf_test.c", ROOT / "src/game_layout.c", *libraries, "-o", lifetime_perf_test)
        run(lifetime_perf_test)
        support_test = out / ("support_test.exe" if sys.platform == "win32" else "support_test")
        run(zig, "cc", *flags, ROOT / "tests/support_test.c", ROOT / "src/support.c", "-o", support_test)
        run(support_test)
        events_test = out / ("events_test.exe" if sys.platform == "win32" else "events_test")
        run(zig, "cc", *flags, ROOT / "tests/events_test.c", ROOT / "src/events.c", "-o", events_test)
        run(events_test)
        controls_test = out / ("map_controls_test.exe" if sys.platform == "win32" else "map_controls_test")
        run(zig, "cc", *flags, ROOT / "tests/map_controls_test.c", "-o", controls_test)
        run(controls_test)
        assert not list(out.glob("*.jsonl")), "Normal release must not create profiling files"
        tested = True
    report = {"version": mod["version"], "target": target, "binary": binary.name,
              "binary_sha256": sha256(binary.read_bytes()), "build_inputs": inputs,
              "toolchain": subprocess.check_output([zig, "version"], text=True).strip(),
              "synthetic_runtime_tests": tested, "gameplay_tested": False}
    (out / "validation.json").write_bytes((json.dumps(report, indent=2) + "\n").encode())
    print(f"Built {target}; native runtime tests: {'PASS' if tested else 'not run on this host'}")


def package(directory, output, source, mod, inputs, require_native_tests=False):
    files = {"mod.toml": packaged_manifest(source), "LICENSE": (ROOT / "LICENSE").read_bytes(),
             "README.md": (ROOT / "README.md").read_bytes(),
             "licenses/Modtopia-LICENSE": (ROOT / "vendor/modtopia/LICENSE").read_bytes(),
             "licenses/bcdec-LICENSE": (ROOT / "licenses/bcdec-LICENSE.txt").read_bytes()}
    reports = {}
    for target, (_, name) in TARGETS.items():
        out = directory / target
        report = json.loads((out / "validation.json").read_text())
        assert report["target"] == target and report["version"] == mod["version"], f"Wrong target/version: {target}"
        assert report["build_inputs"] == inputs, f"Stale or mismatched build inputs: {target}; rebuild this target"
        binary = (out / name).read_bytes()
        assert report["binary"] == name and sha256(binary) == report["binary_sha256"], f"Binary hash mismatch: {target}"
        check_binary(binary, target)
        files[f"bin/{target}/{name}"] = binary
        reports[target] = report
    assert len({r["toolchain"] for r in reports.values()}) == 1, "Targets must use the same compiler version"
    if require_native_tests:
        assert all(r["synthetic_runtime_tests"] for r in reports.values()), "Every target must pass native tests for CI publication"
    output.mkdir(parents=True, exist_ok=True)
    # while the package needs game 3.0.0, its file name says so (the launcher still lists it for 2.0.1)
    path = output / f'minimap-{mod["version"]}{"-pokopia-3.0.0" if RECOMPIA_HOOK_PLAN_WORKAROUND else ""}.pkmod'
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for name, data in sorted(files.items()):
            info = zipfile.ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0))
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            archive.writestr(info, data, compress_type=zipfile.ZIP_DEFLATED)
    with zipfile.ZipFile(path) as archive:
        assert len(files) == 7 and set(archive.namelist()) == set(files) and archive.testzip() is None
        assert tomllib.loads(archive.read("mod.toml").decode())["platforms"] == list(TARGETS)
        for target, (_, name) in TARGETS.items():
            assert sha256(archive.read(f"bin/{target}/{name}")) == reports[target]["binary_sha256"]
    digest = sha256(path.read_bytes())
    report = {"version": mod["version"], "package": path.name, "sha256": digest,
              "platforms": list(TARGETS), "hooks": len(mod["hooks"]["2.0.1"]), "recompia_hook_plan_workaround": RECOMPIA_HOOK_PLAN_WORKAROUND, "sdk_api": "0.6", "loader_requirement": mod["loader"],
              "build_inputs": inputs, "binaries": {target: {k: r[k] for k in
                  ("binary_sha256", "synthetic_runtime_tests", "gameplay_tested", "toolchain")}
                  for target, r in reports.items()}, "package_files": sorted(files)}
    (output / "validation.json").write_bytes((json.dumps(report, indent=2) + "\n").encode())
    path.with_suffix(".pkmod.sha256").write_bytes(f"{digest}  {path.name}\n".encode("ascii"))
    print(json.dumps(report, indent=2))
    return path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--zig", default=shutil.which("zig"), help="Zig executable (tested with 0.17.0)")
    parser.add_argument("--target", choices=TARGETS, help="Build/test one binary only (for CI); no package is produced")
    parser.add_argument("--package-only", action="store_true", help="Combine existing, matching builds into one package; no compiler required")
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build", help="Directory containing per-target binaries/reports")
    parser.add_argument("--out-dir", type=Path, help="Package output directory (default: dist/<version>)")
    parser.add_argument("--require-native-tests", action="store_true", help="Require native runtime tests for every input binary (CI packaging)")
    parser.add_argument("--skip-tests", action="store_true", help="Skip native tests; no runtime validation claim")
    args = parser.parse_args()
    if args.target and args.package_only:
        parser.error("--target and --package-only cannot be combined")
    source, mod = metadata()
    inputs = build_inputs()
    directory = args.build_dir.resolve()
    if not args.package_only:
        if not args.zig:
            parser.error("Install Zig 0.17.0, use scripts/fetch_zig.py, or provide --zig")
        zig = str(Path(args.zig).resolve())
        for target in ([args.target] if args.target else TARGETS):
            build_target(zig, target, directory, mod, inputs, args.skip_tests)
    if not args.target:
        package(directory, (args.out_dir or ROOT / "dist" / mod["version"]).resolve(), source, mod, inputs, args.require_native_tests)


if __name__ == "__main__":
    main()
