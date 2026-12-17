"""Check desktop hosts and run identical guest binaries on x64 and ARM64."""
import argparse
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools.ipa import HOSTS, default_host

BUILD = ROOT / "build"
X64 = BUILD / HOSTS[0x8664]
TRANSLATED = BUILD / HOSTS[0xAA64]
NATIVE = BUILD / "iuwp-native-arm64.exe"
CASES = (
    ("hello", ["two words", "123"], (42, b"Hello from ARM64 iOS!\ntwo words\n123\n", b"")),
    ("memory", [], (17, b"AB", b"ok\n")),
    ("anonshared", [], (0, b"anon shared ok\n", b"")),
    ("machvm", [], (0, b"MVM", b"")),
    ("ports", [], (0, b"ipc ok\n", b"")),
)


def check_pe(exe, machine):
    pe = exe.read_bytes()
    offset, = struct.unpack_from("<I", pe, 0x3c)
    if struct.unpack_from("<4sH", pe, offset) != (b"PE\0\0", machine):
        raise RuntimeError(f"{exe.name} is not a PE for machine {machine:#x}")
    if machine == 0xAA64 and b"unicorn.dll\0" in pe.lower():
        raise RuntimeError(f"{exe.name} must be independent of the x64 Unicorn DLL")
    print(f"PE checked ({machine:#x}): {exe.name}")


def check_guest(exe):
    for guest, args, expected in CASES:
        proc = subprocess.run([exe, BUILD / guest, *args], capture_output=True, timeout=15)
        actual = proc.returncode, proc.stdout, proc.stderr
        if actual != expected:
            raise RuntimeError(f"{guest}: expected {expected!r}, got {actual!r}")
        print(f"{exe.name} {guest}: exit={proc.returncode}, output={proc.stdout!r}")


def package():
    # Use an explicit list. The build tree also contains installed apps,
    # captures and diagnostics that do not belong in a test kit.
    files = [X64, TRANSLATED, NATIVE, BUILD / "unicorn.dll", Path(__file__).resolve(),
             ROOT / "tools/ipa.py", ROOT / "third_party/idroid/scripts/ipa_preflight.py"]
    files.extend(BUILD / guest for guest, _, _ in CASES)
    for project in ("idroid", "ioswine", "x86sim"):
        files.extend(ROOT / "third_party" / project / name for name in ("LICENSE", "README.md"))
    target = BUILD / "iUWP-desktop-check.zip"
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        archive = Path(tmp) / target.name
        with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as out:
            for path in files:
                out.write(path, path.relative_to(ROOT))
            for name in ("COPYING", "COPYING_GLIB", "COPYING.LGPL2"):
                out.write(ROOT / ".cache/unicorn-src" / name, f"third_party/unicorn/{name}")
            out.writestr("README.txt", "iUWP desktop checks for Windows x64 / ARM64\r\n"
                         "Extract the whole archive and run python tests/arm64.py from its root.\r\n"
                         "Only Python 3 and its standard library are needed. No Apple firmware is included.\r\n"
                         "Use the bundled test binaries only. The desktop hosts are not sandboxed.\r\n")
        archive.replace(target)
    print(f"Packaged {target}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pack", action="store_true", help="build an offline test kit from this checkout")
    args = parser.parse_args()
    for exe in (X64, BUILD / "unicorn.dll"):
        check_pe(exe, 0x8664)
    for exe in (TRANSLATED, NATIVE):
        check_pe(exe, 0xAA64)
    # Use the launcher's native machine check even under emulated Python.
    if default_host() == TRANSLATED:
        for exe in (TRANSLATED, NATIVE):
            check_guest(exe)
    else:
        check_guest(X64)
        print("ARM64 execution skipped on x64.")
    if args.pack:
        package()


if __name__ == "__main__":
    main()
