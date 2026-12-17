"""Import an unencrypted development IPA and launch it on Windows x64 or ARM64."""
import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import plistlib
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
HOSTS = {0x8664: "iuwp.exe", 0xAA64: "iuwp-arm64.exe"}  # IMAGE_FILE_MACHINE_AMD64, ARM64


def native_machine():
    # A Python process running under emulation may have a different machine type.
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.GetCurrentProcess.restype = ctypes.c_void_p
    machine = ctypes.c_ushort
    kernel.IsWow64Process2.argtypes = (ctypes.c_void_p, ctypes.POINTER(machine), ctypes.POINTER(machine))
    process, native = machine(), machine()
    if not kernel.IsWow64Process2(kernel.GetCurrentProcess(), ctypes.byref(process), ctypes.byref(native)):
        raise ctypes.WinError(ctypes.get_last_error())
    return native.value


def default_host():
    machine = native_machine()
    if machine not in HOSTS:
        raise ValueError(f"unsupported Windows machine {machine:#x}, specify --host")
    return ROOT / "build" / HOSTS[machine]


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


def show_error(message):
    ctypes.windll.user32.MessageBoxW(None, str(message), "iUWP", 0x10)


def stage_uikit(folder, runtime):
    """Prepare a private read-only guest mount for this launch only."""
    bridge = ROOT / "build/Runtime/iUWPUIKit.dylib"
    if not bridge.is_file():
        raise ValueError("missing UIKit runtime, run ./build.ps1 -Test")
    shutil.copyfile(bridge, runtime / bridge.name)
    original = (folder / "Info.plist").read_bytes()
    info = plistlib.loads(original)
    if not isinstance(info, dict):
        raise ValueError("invalid application property list")
    # UIApplicationMain with no explicit principal reads this key. Never
    # replace a custom application class, scene configuration or delegate.
    if "NSPrincipalClass" not in info:
        info["NSPrincipalClass"] = "IUWPLocalApplication"
        fmt = plistlib.FMT_BINARY if original.startswith(b"bplist00") else plistlib.FMT_XML
        (runtime / "Application.plist").write_bytes(plistlib.dumps(info, fmt=fmt, sort_keys=False))


def run(library, identifier, args, dyld, cache=None, sysroot=None, *, host=None, window=False,
        display=None, frame=None, trace=False, timeout_ms=None, instruction_limit=None, tap=None, uikit=False):
    home = location(library, identifier)
    record = json.loads((home / "current.json").read_text(encoding="utf-8"))
    if record["identifier"] != identifier or not re.fullmatch("[0-9a-f]{32}", record["version"]):
        raise ValueError("invalid installation record")
    folder = home / record["version"]
    command = [host or default_host(), "--bundle-id", identifier]
    if window:
        command.append("--window")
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
    tail = ["--home", home / "data", folder / component(record["executable"]), *args]
    if uikit:
        with tempfile.TemporaryDirectory(prefix="iuwp-ui-") as tmp:
            runtime = Path(tmp)
            stage_uikit(folder, runtime)
            return launch_host([*command, "--uikit-runtime", runtime, *tail], identifier, window)
    return launch_host([*command, *tail], identifier, window)


def launch_host(command, identifier, window):
    if window and sys.stderr is None:
        # pythonw has no console. Keep diagnostics for failed launches.
        with tempfile.TemporaryFile() as errors:
            code = subprocess.run(command, creationflags=subprocess.CREATE_NO_WINDOW, stderr=errors).returncode
            if code:
                errors.seek(0)
                details = errors.read(4096).decode("utf-8", "replace").strip()
                show_error(f"{identifier} exited with code {code}\n{details}")
            return code
    return subprocess.run(command).returncode


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--library", type=Path, default=Path(os.environ["LOCALAPPDATA"]) / "iUWP" / "Apps")
    actions = parser.add_subparsers(dest="action", required=True)
    add = actions.add_parser("install")
    add.add_argument("ipa", type=Path)
    launch = actions.add_parser("run")
    launch.add_argument("--host", type=Path, help="override the native Windows runtime executable")
    launch.add_argument("--window", action="store_true", help="open an interactive desktop window")
    launch.add_argument("--uikit", action="store_true", help="load the local UIKit display and input runtime")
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
    cli = parser.parse_args(argv)
    try:
        if cli.action == "install":
            install(cli.library, cli.ipa)
            return 0
        if cli.window and (cli.frame is not None or cli.tap is not None):
            launch.error("--window cannot be combined with --frame or --tap")
        if cli.uikit and (not cli.sysroot or not (cli.window or (cli.display and cli.frame))):
            launch.error("--uikit requires --sysroot and either --window or --display with --frame")
        return run(cli.library, cli.identifier, cli.args, cli.dyld, cli.cache, cli.sysroot,
                   host=cli.host, window=cli.window, uikit=cli.uikit,
                   display=cli.display, frame=cli.frame, trace=cli.trace, timeout_ms=cli.timeout_ms,
                   instruction_limit=cli.instruction_limit, tap=cli.tap)
    except (OSError, ValueError, EOFError, RuntimeError, KeyError, TypeError, plistlib.InvalidFileException,
            zipfile.BadZipFile, xml.parsers.expat.ExpatError, struct.error, zlib.error, OverflowError) as error:
        if getattr(cli, "window", False) and sys.stderr is None:
            show_error(error)
        else:
            print(f"iuwp: {error}", file=sys.stderr)
        return 125


if __name__ == "__main__":
    sys.exit(main())
