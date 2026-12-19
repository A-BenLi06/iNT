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
sys.path.insert(0, str(ROOT / "tests"))
from tools.ipa import HOSTS, default_host
from arm64e import FORMATS, authenticated_image

BUILD = ROOT / "build"
X64 = BUILD / HOSTS[0x8664]
TRANSLATED = BUILD / HOSTS[0xAA64]
NATIVE = BUILD / "iuwp-native-arm64.exe"
CASES = (
    ("hello", ["two words", "123"], (42, b"Hello from ARM64 iOS!\ntwo words\n123\n", b"")),
    ("memory", [], (17, b"AB", b"ok\n")),
    ("anonshared", [], (0, b"anon shared ok\n", b"")),
    ("machvm", [], (0, b"MVM", b"")),
    ("mementry", [], (0, b"", b"")),
    ("ports", [], (0, b"ipc ok\n", b"")),
    ("notifications", [], (0, b"", b"")),
    ("vectorio", [], (0, b"vector ok\n", b"vector ok\n")),
)
# The experimental native host cannot schedule workqueues or deferred waits.
TRANSLATED_CASES = CASES + (
    ("workinterval", [], (0, b"", b"")),
    ("vnode", [], (0, b"vnode ok\n", b"")),
    ("kqvnode", [], (0, b"kqvnode ok\n", b"")),
)


def check_pe(exe, machine):
    pe = exe.read_bytes()
    offset, = struct.unpack_from("<I", pe, 0x3c)
    if struct.unpack_from("<4sH", pe, offset) != (b"PE\0\0", machine):
        raise RuntimeError(f"{exe.name} is not a PE for machine {machine:#x}")
    if b"unicorn.dll\0" in pe.lower():
        raise RuntimeError(f"{exe.name} must be independent of the Unicorn DLL")
    if exe == TRANSLATED:
        # A valid ARM64 PE can still contain the upstream _WIN64 x86 thunk.
        # Check the callback template even on a cross-compiling x64 host.
        arm64 = struct.pack("<4I", 0xD503245F, 0x58000061, 0x58000090, 0xD61F0200)
        x64 = bytes.fromhex("488910488b50084883ec10ff5010")
        if arm64 not in pe or x64 in pe:
            raise RuntimeError(f"{exe.name} has an incompatible JIT exception callback")
    print(f"PE checked ({machine:#x}): {exe.name}")


def check_guest(exe):
    with tempfile.TemporaryDirectory() as home:
        for guest, args, expected in (CASES if exe == NATIVE else TRANSLATED_CASES):
            options = ["--home", home] if guest in ("vectorio", "vnode", "kqvnode") else []
            proc = subprocess.run([exe, *options, BUILD / guest, *args], capture_output=True, timeout=15)
            actual = proc.returncode, proc.stdout, proc.stderr
            if actual != expected:
                raise RuntimeError(f"{guest}: expected {expected!r}, got {actual!r}")
            if guest == "vectorio" and (Path(home) / "vector.bin").read_bytes() != b"abcdef":
                raise RuntimeError(f"{exe.name}: unexpected bytes after writev")
            print(f"{exe.name} {guest}: exit={proc.returncode}, output={proc.stdout!r}")
        if exe != NATIVE:
            check_authenticated_calls(exe, Path(home))


def check_authenticated_calls(exe, root):
    # The loader and guest CPU need separate state with matching PAC keys.
    # No Apple libraries or system directory needed.
    bundle = root / "Probe.app"
    library = bundle / "Frameworks/libadd.dylib"
    library.parent.mkdir(parents=True)
    library.write_bytes((BUILD / library.name).read_bytes())
    home = root / "data"
    home.mkdir()
    guest = bundle / "probe"
    for fmt, name in FORMATS.items():
        guest.write_bytes(authenticated_image(fmt))
        p = subprocess.run([exe, "--home", home, guest], capture_output=True, timeout=15)
        if (p.returncode, p.stdout, p.stderr) != (56, b"", b""):
            raise RuntimeError(f"{exe.name} {name}: expected exit 56, got {p.returncode}, "
                               f"stdout={p.stdout!r}, stderr={p.stderr!r}")
        print(f"{exe.name} {name}: exit={p.returncode}")

    # Keep Clang's PACIBSP, return 56 and exercise RETAB with and without
    # a flipped signature bit. A backend treating both instructions as plain
    # NOP/RET would otherwise also pass the positive call tests above.
    sample = authenticated_image(1)
    start = sample.index(struct.pack("<I", 0xD503237F))
    for corrupt in (False, True):
        # mov w0,#56; nop or eor x30,x30,#(1<<48); retab
        struct.pack_into("<III", sample, start + 4, 0x52800700,
                         0xD25003DE if corrupt else 0xD503201F, 0xD65F0FFF)
        guest.write_bytes(sample)
        p = subprocess.run([exe, "--home", home, guest], capture_output=True, timeout=15)
        if p.returncode != (125 if corrupt else 56) or p.stdout or bool(p.stderr) != corrupt:
            raise RuntimeError(f"{exe.name} RETAB corrupt={corrupt}: {p!r}")
    print(f"{exe.name} RETAB accepted an intact return address and rejected a damaged signature")

    # AUTDA and AUTDB preserve the tag byte. A damaged signature sets
    # bits 54:53 to 01 or 10 respectively, even with the same modifier.
    for key in (0, 1):
        for corrupt in (False, True):
            expected = 0xab00 | ((key + 1) << 5 if corrupt else 0)
            struct.pack_into("<9I", sample, start,
                             0xd2f56000, 0xd2802461,  # x0 = 0xab << 56, x1 = 0x123
                             0xdac10820 | key << 10,  # pacda/db x0,x1
                             0xd24f0000 if corrupt else 0xd503201f,  # flip bit 49
                             0xdac11820 | key << 10,  # autda/db x0,x1
                             0xd2e00002 | expected << 5,  # movz x2,expected,lsl 48
                             0xeb02001f, 0x1a9f17e0, 0xd65f03c0)  # cmp x0,x2; cset w0,eq; ret
            guest.write_bytes(sample)
            p = subprocess.run([exe, "--home", home, guest], capture_output=True, timeout=15)
            if (p.returncode, p.stdout, p.stderr) != (1, b"", b""):
                raise RuntimeError(f"{exe.name} data key={key} corrupt={corrupt}: {p!r}")
    print(f"{exe.name} AUTDA and AUTDB preserved tags and reported both signature errors")


def package():
    # Use an explicit list. The build tree also contains installed apps,
    # captures and diagnostics that do not belong in a test kit.
    files = [X64, TRANSLATED, NATIVE, Path(__file__).resolve(), ROOT / "tests/arm64e.py",
             BUILD / "pac-template", BUILD / "libadd.dylib",
             ROOT / "tests/network.py", BUILD / "internet", BUILD / "netcheck", BUILD / "socketpair",
             BUILD / "necp", BUILD / "dnssd", BUILD / "kqread",
             ROOT / "tools/ipa.py", ROOT / "third_party/idroid/scripts/ipa_preflight.py"]
    files.extend(BUILD / guest for guest, _, _ in TRANSLATED_CASES)
    for project in ("idroid", "ioswine", "x86sim"):
        files.extend(ROOT / "third_party" / project / name for name in ("LICENSE", "README.md"))
    target = BUILD / "iUWP-desktop-check.zip"
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        archive = Path(tmp) / target.name
        with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as out:
            for path in files:
                out.write(path, path.relative_to(ROOT))
            for name in ("COPYING", "COPYING_GLIB", "COPYING.LGPL2"):
                source = BUILD / "x64" / name
                if source.read_bytes() != (BUILD / "arm64" / name).read_bytes():
                    raise RuntimeError(f"Unicorn license mismatch for {name}")
                out.write(source, f"third_party/unicorn/{name}")
            out.writestr("README.txt", "iUWP desktop checks for Windows x64 / ARM64\r\n"
                         "Extract the whole archive and run python tests/arm64.py from its root.\r\n"
                         "Only Python 3 and its standard library are needed. No Apple firmware is included.\r\n"
                         "The translated host also checks three ARM64e authenticated calls.\r\n"
                         "Run python tests/network.py for TCP checks using only local loopback servers.\r\n"
                         "Use the bundled test binaries only. The desktop hosts are not sandboxed.\r\n")
        archive.replace(target)
    print(f"Packaged {target}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pack", action="store_true", help="build an offline test kit from this checkout")
    args = parser.parse_args()
    check_pe(X64, 0x8664)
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
