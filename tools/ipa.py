"""Import an unencrypted development IPA and launch it in the x64 runtime."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import uuid
import xml.parsers.expat
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "third_party/idroid/scripts"))
import ipa_preflight as upstream

MAX_INSTALL = 2 << 30
MAX_IMAGE = 256 << 20


def component(value):
    if (not isinstance(value, str) or not value or value.endswith((".", " "))
            or any(ch in '<>:"/\\|?*' or ord(ch) < 32 for ch in value)
            or os.path.isreserved(value)):
        raise ValueError(f"invalid Windows path component {value!r}")
    return value


def location(library, identifier):
    if not re.fullmatch(r"[a-zA-Z0-9.-]+", identifier):
        raise ValueError("invalid bundle identifier")
    return library / hashlib.sha256(identifier.encode()).hexdigest()


def install(library, path):
    with zipfile.ZipFile(path) as archive:
        if sum(i.file_size for i in archive.infolist()) > MAX_INSTALL:
            raise ValueError("uncompressed IPA exceeds installation budget")
        root, members, info, executable, slices = upstream.preflight(archive)
        bundle = info["CFBundleIdentifier"]
        name = component(info["CFBundleExecutable"])
        home = location(library, bundle)
        home.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=home) as tmp:
            stage = Path(tmp) / "bundle"
            stage.mkdir()
            used = set()
            total = 0
            for key in members:
                relative = key.removeprefix(root)
                parts = [component(p) for p in relative.split("/")]
                target = stage.joinpath(*parts)
                if target in used:
                    raise ValueError(f"duplicate Windows path {relative}")
                used.add(target)
                item = upstream.member(archive, members, root, relative, 1)
                total += item.file_size
                if total > MAX_INSTALL:
                    raise ValueError("expanded bundle exceeds installation budget")
                target.parent.mkdir(parents=True, exist_ok=True)
                with archive.open(item) as source, target.open("xb") as dest:
                    if relative == name:
                        # Prefer plain ARM64 when a universal file also contains ARM64e.
                        def subtype(pair):
                            source.seek(pair[0] + 8)
                            return struct.unpack("<I", source.read(4))[0] & 0xffffff
                        start, size = min(slices, key=subtype)
                        if size > MAX_IMAGE:
                            raise ValueError("executable exceeds runtime budget")
                        source.seek(start)
                        dest.write(upstream.read_at(source, start, size, item.file_size))
                    else:
                        shutil.copyfileobj(source, dest)
            version = uuid.uuid4().hex
            record = dict(identifier=bundle, executable=name, version=version)
            manifest = Path(tmp) / "current.json"
            manifest.write_text(json.dumps(record), encoding="utf-8")
            for subdir in ("Documents", "Library", "tmp"):
                (home / "data" / subdir).mkdir(parents=True, exist_ok=True)
            stage.rename(home / version)
            manifest.replace(home / "current.json")
        print(bundle)


def run(library, identifier, args, dyld, cache=None, sysroot=None, *, display=None, frame=None,
        trace=False, timeout_ms=None, instruction_limit=None, tap=None):
    home = location(library, identifier)
    record = json.loads((home / "current.json").read_text(encoding="utf-8"))
    if record["identifier"] != identifier or not re.fullmatch("[0-9a-f]{32}", record["version"]):
        raise ValueError("invalid installation record")
    folder = home / record["version"]
    command = [ROOT / "build/iuwp.exe", "--bundle-id", identifier]
    if trace:
        command.append("--trace")
    for option, value in (("--display", display), ("--frame", frame), ("--timeout-ms", timeout_ms),
                          ("--instruction-limit", instruction_limit), ("--tap", tap)):
        if value is not None:
            command.extend([option, str(value)])
    if sysroot:
        command.extend(["--sysroot", sysroot])
    if dyld:
        command.extend(["--dyld", dyld])
    if cache:
        command.extend(["--cache", cache])
    command.extend(["--home", home / "data", folder / component(record["executable"])])
    return subprocess.run([*command, *args]).returncode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--library", type=Path, default=Path(os.environ["LOCALAPPDATA"]) / "iUWP" / "Apps")
    actions = parser.add_subparsers(dest="action", required=True)
    add = actions.add_parser("install")
    add.add_argument("ipa", type=Path)
    launch = actions.add_parser("run")
    launch.add_argument("--dyld", type=Path)
    launch.add_argument("--cache", type=Path)
    launch.add_argument("--sysroot", type=Path)
    launch.add_argument("--display")
    launch.add_argument("--frame", type=Path)
    launch.add_argument("--tap", help="send one tap after the first frame using X,Y image fractions")
    launch.add_argument("--trace", action="store_true")
    launch.add_argument("--timeout-ms", type=int)
    launch.add_argument("--instruction-limit", type=int)
    launch.add_argument("identifier")
    launch.add_argument("args", nargs=argparse.REMAINDER)
    cli = parser.parse_args()
    try:
        if cli.action == "install":
            install(cli.library, cli.ipa)
            return 0
        return run(cli.library, cli.identifier, cli.args, cli.dyld, cli.cache, cli.sysroot,
                   display=cli.display, frame=cli.frame, trace=cli.trace, timeout_ms=cli.timeout_ms,
                   instruction_limit=cli.instruction_limit, tap=cli.tap)
    except (OSError, ValueError, EOFError, RuntimeError, KeyError, TypeError,
            zipfile.BadZipFile, xml.parsers.expat.ExpatError, struct.error, zlib.error, OverflowError) as error:
        print(f"iuwp: {error}", file=sys.stderr)
        return 125


if __name__ == "__main__":
    sys.exit(main())
