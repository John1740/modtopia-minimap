"""Fetch the pinned official Zig toolchain and verify its archive checksum."""
from pathlib import Path
import hashlib
import json
import platform
import sys
import tarfile
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    metadata = json.loads((ROOT / "scripts/toolchain.json").read_text())
    machine = platform.machine().lower()
    arch = "aarch64" if machine in ("arm64", "aarch64") else "x86_64" if machine in ("amd64", "x86_64") else None
    system = {"win32": "windows", "linux": "linux", "darwin": "macos"}.get(sys.platform)
    key = f"{arch}-{system}"
    if key not in metadata["downloads"]:
        raise SystemExit(f"No pinned toolchain for {key}; install Zig {metadata['version']} manually.")
    entry = metadata["downloads"][key]
    directory = ROOT / ".cache/toolchains"
    directory.mkdir(parents=True, exist_ok=True)
    archive = directory / entry["tarball"].rsplit("/", 1)[1]
    if not archive.exists():
        with urllib.request.urlopen(entry["tarball"], timeout=120) as source, archive.open("wb") as dest:
            while chunk := source.read(1024 * 1024):
                dest.write(chunk)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != entry["shasum"]:
        raise SystemExit(f"Toolchain checksum mismatch: {archive}; remove this archive and retry.")
    if archive.suffix == ".zip":
        with zipfile.ZipFile(archive) as source:
            for name in source.namelist():
                if not (directory / name).resolve().is_relative_to(directory.resolve()):
                    raise SystemExit("Unsafe archive path")
            source.extractall(directory)
        folder = archive.stem
    else:
        with tarfile.open(archive, "r:xz") as source:
            source.extractall(directory, filter="data")
        folder = archive.name.removesuffix(".tar.xz")
    executable = directory / folder / ("zig.exe" if system == "windows" else "zig")
    assert executable.is_file()
    print(executable.resolve())


if __name__ == "__main__":
    main()
