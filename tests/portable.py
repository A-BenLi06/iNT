"""Check a portable preview and run it on its matching Windows architecture."""
import _winapi
import argparse
import ctypes as ct
from ctypes import wintypes as wt
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import subprocess
import struct
import tempfile
import time
import zipfile

from PIL import Image

from arm64 import check_pe
from lifecycle import BUILD, enum_proc, isolated_desktop, launcher, spawn, user


TAPLAMP = "org.ioswine.fixture.taplamp"
PASTEBOARD = ("build/phase3-sessiond.exe", "build/iuwp_phase3.dll", "build/Runtime/iUWPPasted")


def check_archive_path(name):
    path = PurePosixPath(name)
    if (path.is_absolute() or path.as_posix() != name or ".." in path.parts or
            any(os.path.isreserved(part) for part in path.parts) or path.suffix.lower() in {".ipa", ".ipsw", ".dmg"}):
        raise ValueError(f"unexpected archive path {name!r}")


def check_pasteboard_payload(payload, manifest, entries):
    metadata = manifest.get("isolatedPasteboard")
    notice = "licenses/isolated-pasteboard-NOTICE.txt"
    archive = "source/pasteboard-source.zip"
    if not metadata:
        if set((*PASTEBOARD, notice, archive)) & entries:
            raise ValueError("unexpected independent pasteboard payload in the base package")
        return
    expected = manifest["sha256"]
    if (manifest["platform"] != "win-x64" or metadata.get("platform") != "win-x64" or metadata.get("schema") != 1 or
            not set((*PASTEBOARD, notice, archive)) <= entries or
            metadata.get("sourceSha256") != expected.get(archive) or metadata.get("noticeSha256") != expected.get(notice) or
            metadata.get("binaries") != {name.removeprefix("build/"): expected.get(name) for name in PASTEBOARD}):
        raise ValueError("independent pasteboard manifest does not match the payload")
    with payload.open(PASTEBOARD[2]) as worker:
        header = worker.read(32)
        if len(header) != 32:
            raise ValueError("truncated independent pasteboard guest worker")
        magic, cpu, _, kind = struct.unpack_from("<IIII", header)
        if (magic, cpu, kind) != (0xFEEDFACF, 0x100000C, 2):
            raise ValueError("unexpected independent pasteboard guest worker")
    with zipfile.ZipFile(io.BytesIO(payload.read(archive))) as source:
        files = {name.rstrip("/") for name in source.namelist()}
        if len(files) != len(source.namelist()) or len(files) != len({name.casefold() for name in files}):
            raise ValueError("duplicate independent pasteboard source entry")
        for name in files:
            check_archive_path(name)
        required = {"rebuild.ps1", "NOTICE.txt", "phase3/Cargo.lock", "phase3/bridge.rs", "phase3/daemon.rs",
                    "phase3/.cargo/config.toml", "origins/LICENSE", "origins/wsm.json", "origins/rust-src-1.90.0.tar.xz",
                    "upstream/src/bin/wsm-sessiond.rs", "src/guest/pasteboard.m", "third_party/ioswine/LICENSE",
                    "third_party/ioswine/pasted/provider.m"}
        if not required <= files or not any(name.startswith("phase3/vendor/") for name in files):
            raise ValueError("missing independent pasteboard corresponding source or notices")
        wsm = metadata["wsm"]
        if json.loads(source.read("origins/wsm.json")) != wsm or source.read("NOTICE.txt") != payload.read(notice):
            raise ValueError("independent pasteboard source provenance does not match the payload")
        with source.open(f"origins/wsm-{wsm['revision']}.tar.gz") as upstream:
            if hashlib.file_digest(upstream, "sha256").hexdigest() != wsm["sha256"]:
                raise ValueError("independent pasteboard upstream source digest mismatch")


def unpack(archive, destination):
    with zipfile.ZipFile(archive) as payload:
        manifest = json.loads(payload.read("package.json"))
        expected = manifest["sha256"]
        entries = payload.infolist()
        if len({info.filename.rstrip("/").casefold() for info in entries}) != len(entries):
            raise ValueError("duplicate package entry")
        if {info.filename for info in entries if not info.is_dir()} != set(expected) | {"package.json"}:
            raise ValueError("package entries do not match the manifest")
        for info in entries:
            check_archive_path(info.filename.rstrip("/"))
        for name, digest in expected.items():
            with payload.open(name) as asset:
                if hashlib.file_digest(asset, "sha256").hexdigest() != digest:
                    raise ValueError(f"package hash mismatch for {name}")
        if firmware := manifest.get("firmware"):
            for name, key in (("build/iuwp-firmware.exe", "binarySha256"),
                              ("source/firmware-source.zip", "sourceSha256")):
                if expected[name].lower() != firmware[key].lower():
                    raise ValueError(f"firmware distribution hash mismatch for {name}")
        check_pasteboard_payload(payload, manifest, {info.filename for info in entries if not info.is_dir()})
        payload.extractall(destination)
    return manifest


def check_manager_import(manager, library, sysroot, logs):
    user.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ct.c_int]
    command = [manager, "--library", library, "--sysroot", sysroot, BUILD / "TapLamp.ipa"]
    home = launcher.location(library, TAPLAMP)
    record = home / "current.json"
    with isolated_desktop() as (name, desktop):
        process = spawn(command, name, logs / "manager.log", logs / "manager.err")
        try:
            windows = []

            @enum_proc
            def find(hwnd, unused):
                pid = wt.DWORD()
                if user.GetWindowThreadProcessId(hwnd, ct.byref(pid)) and pid.value == process.pid:
                    title = ct.create_unicode_buffer(256)
                    user.GetWindowTextW(hwnd, title, len(title))
                    if title.value.startswith("iNT ·"):
                        windows.append(hwnd)
                return True

            deadline = time.monotonic() + 40
            while (not windows or not record.is_file()) and time.monotonic() < deadline:
                if _winapi.WaitForSingleObject(process.handle, 100) == 0:
                    break
                if not windows:
                    user.EnumDesktopWindows(desktop, find, 0)
            if not record.is_file():
                raise RuntimeError("portable iNT Manager did not import the selected IPA")
            if not windows or not user.PostMessageW(windows[0], 0x10, 0, 0):  # WM_CLOSE
                raise RuntimeError("portable iNT Manager window did not open")
            if _winapi.WaitForSingleObject(process.handle, 10000) or _winapi.GetExitCodeProcess(process.handle):
                raise RuntimeError("portable iNT Manager did not close normally")
        finally:
            if _winapi.WaitForSingleObject(process.handle, 0):
                _winapi.TerminateProcess(process.handle, 1)
                _winapi.WaitForSingleObject(process.handle, 10000)
            _winapi.CloseHandle(process.handle)
    launcher.installation(home, TAPLAMP)


def check_isolated_pasteboard(command, ipa, sysroot, cwd):
    installed = subprocess.run([*command, "install", ipa], cwd=cwd, check=True, capture_output=True, timeout=30)
    identifier = installed.stdout.strip().decode("ascii")
    result = subprocess.run([*command, "run", "--sysroot", sysroot, "--network", "off", "--isolated-pasteboard",
                             "--timeout-ms", "60000", "--instruction-limit", "1000000000", "--trace", identifier],
                            cwd=cwd, capture_output=True, timeout=75)
    stdout, stderr = result.stdout, result.stderr
    expected = b"private general board: empty, Unicode, 192 KiB, 256 KiB limit, replacement"
    if (result.returncode or stdout.splitlines() != [expected] or stderr.count(b"service-start pid=") != 1 or
            any(stderr.count(event) < 2 for event in (b"ipc=aux size=40", b"ipc=entry size=196608", b"ipc=entry size=262144"))):
        raise RuntimeError(f"independent pasteboard smoke failed: {stdout!r}, {stderr[-2000:]!r}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("sysroot", type=Path, nargs="?", help="run the native preview with this iOS runtime")
    parser.add_argument("--pasteboard-probe", type=Path, help="run the optional independent clipboard with a local smoke-test IPA")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=BUILD, prefix="iNT 包验收 ") as folder:
        root = Path(folder)
        package, library, bitmap = root / "unpacked", root / "apps", root / "TapLamp.bmp"
        manifest = unpack(args.archive, package)
        machine, library_folder = {"win-x64": (0x8664, "Library"), "win-arm64": (0xaa64, "Library-arm64")
                                   }[manifest["platform"]]
        manager = package / "build" / library_folder / "iUWP.Library.exe"
        binaries = [manager, manager.with_name("coreclr.dll"), manager.with_name("wpfgfx_cor3.dll"),
                    package / "build" / launcher.HOSTS[machine], package / "python/python.exe",
                    package / "python/python314.dll", *(package / "python/packages").rglob("*.pyd")]
        if manifest.get("firmware"):
            binaries.append(package / "build/iuwp-firmware.exe")
        if manifest.get("isolatedPasteboard"):
            binaries.extend(package / name for name in PASTEBOARD[:2])
        for binary in binaries:
            check_pe(binary, machine)
        report = {"packagingRevision": manifest["packagingRevision"], "platform": manifest["platform"],
                  "payloadsVerified": len(manifest["sha256"]), "nativeHeadersVerified": len(binaries)}
        if args.pasteboard_probe and (not manifest.get("isolatedPasteboard") or not args.sysroot or launcher.native_machine() != machine):
            parser.error("--pasteboard-probe requires the independent pasteboard package and a native Windows x64 system runtime")
        if not args.sysroot or launcher.native_machine() != machine:
            print(json.dumps({**report, "runtimeValidated": False}))
            return
        sysroot = args.sysroot.resolve(strict=True)
        os.environ["PATH"] = str(Path(os.environ["SystemRoot"]) / "System32")
        check_manager_import(manager, library, sysroot, root)
        command = [package / "python/python.exe", "-B", package / "tools/ipa.py", "--library", library]
        subprocess.run([*command, "run", "--uikit", "--sysroot", sysroot, "--display", "360x540",
                        "--frame", bitmap, "--close-after-frame", TAPLAMP],
                       cwd=root, check=True, timeout=70)
        with Image.open(bitmap) as frame:
            if frame.size != (360, 540) or frame.getpixel((180, 270))[:3] != (0, 0, 255):
                raise RuntimeError("unexpected portable TapLamp frame")
        if args.pasteboard_probe:
            check_isolated_pasteboard(command, args.pasteboard_probe.resolve(strict=True), sysroot, root)
            report["isolatedPasteboardValidated"] = True
    print(json.dumps({**report, "runtimeValidated": True, "firstFrame": True,
                      "managerLaunched": True, "managerImportedIpa": True,
                      "pathRestrictedToSystem32": True}))


if __name__ == "__main__":
    main()
