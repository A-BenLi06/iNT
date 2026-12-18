# SPDX-License-Identifier: GPL-3.0-only
"""Compare identical ARM64 guests on the Unicorn and WSM x64 hosts."""
import argparse
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build"
HOSTS = [BUILD / "iuwp.exe", ROOT / ".cache/wsm-probe/probe.exe"]


def check(name, args=(), code=0, stdout=b"", stderr=b"", *, options=()):
    for host in HOSTS:
        p = subprocess.run([host, *options, BUILD / name, *args], capture_output=True, timeout=60)
        actual = p.returncode, p.stdout, p.stderr
        if actual != (code, stdout, stderr):
            raise RuntimeError(f"{host.name} failed {name}: {actual!r}")
    # A redirected Windows console can use a legacy code page. Escape
    # non-ASCII arguments in diagnostics only, never in guest argv.
    case = " ".join([Path(name).name, *args]).encode("ascii", "backslashreplace").decode("ascii")
    print(f"Matched {case} (exit {code}, stdout and stderr)")


def check_limits():
    # The finite hello case catches an ignored instruction cap. The traps
    # loop has no SVC, and the clock test must not hit the instruction cap.
    one = ("--instruction-limit", "1")
    timed = ("--timeout-ms", "30", "--instruction-limit", "1000000000000")
    for options, guest in ((one, ("hello",)), (one, ("traps", "loop")), (timed, ("traps", "loop"))):
        for host in HOSTS:
            p = subprocess.run([host, *options, BUILD / guest[0], *guest[1:]], capture_output=True, timeout=5)
            if p.returncode != 125 or p.stdout or b"execution budget" not in p.stderr:
                raise RuntimeError(f"{host.name} failed {options}: {p!r}")
        print(f"Matched {' '.join(guest)} interruption ({options[0]} {options[1]})")


def check_pac():
    if not (BUILD / "pac-template").is_file():
        print("SKIP authenticated calls: run ./build.ps1 -Test to build pac-template")
        return
    sys.path.insert(0, str(ROOT / "tests"))
    from arm64 import check_authenticated_calls
    from arm64e import authenticated_image
    for host in HOSTS:
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            check_authenticated_calls(host, root)

            # Exercise register handoff for FP16 vector and scalar compares
            # without requiring a system image. The arm64e fixture enables
            # FP16 on Unicorn. Replace only this test's 48-byte main.
            guest = root / "Probe.app/probe"
            sample = authenticated_image(1)
            start = sample.index(struct.pack("<I", 0xD503237F))
            struct.pack_into("<12I", sample, start,
                             0x0F03FE0A, 0x0F00FC0C,  # fmov v10.4h,#1.0 and v12.4h,#2.0
                             0x2ECA2580, 0x2ECC2541,  # fcmgt v0.4h,v12.4h,v10.4h and reverse
                             0x1EE02148, 0x1EEC1548,  # fcmp h10,#0; fccmp h10,h12,#8,ne
                             0x1A9F57E0, 0x0E013C01,  # cset w0,mi; umov w1,v0.b[0]
                             0x0E013C22, 0x4B000020,  # umov w2,v1.b[0]; sub w0,w1,w0
                             0x4B020000, 0xD65F03C0)  # sub w0,w0,w2; ret
            guest.write_bytes(sample)
            p = subprocess.run([host, "--home", root / "data", guest], capture_output=True, timeout=15)
            if (p.returncode, p.stdout, p.stderr) != (254, b"", b""):
                raise RuntimeError(f"{host.name} FP16 comparison failed: {p!r}")
            print(f"{host.name} FP16: exit=254")


def check_system(sysroot):
    # Require the same outputs as tests/firmware.py even if both hosts regress.
    options = ("--sysroot", sysroot, "--timeout-ms", "45000")
    check("system", stdout=b"IUWPProbe 42 - -\n", options=options)
    check("foundation", ("Straße 你好",), stdout="STRASSE 你好\n".encode(), options=options)
    for name in ("dispatch", "pthread", "mutex", "condition", "after"):
        check(name, stdout=b"" if name == "mutex" else f"{name} ok\n".encode(), options=options)


def check_uikit(sysroot):
    from PIL import Image

    # Launch the installed unmodified IPA through the regular loader. Check
    # the application callback and every pixel, including guest-rendered text.
    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder)
        cli = [sys.executable, ROOT / "tools/ipa.py", "--library", root / "apps"]
        app = "org.ioswine.fixture.taplamp"
        install = subprocess.run([*cli, "install", BUILD / "TapLamp.ipa"], capture_output=True, timeout=60)
        if install.returncode or install.stdout.strip() != app.encode():
            raise RuntimeError(f"TapLamp install failed: {install!r}")
        expected = b"TapLamp: scene connected (OFF)\nTapLamp: touchUpInside -> ON\n"
        reference = None
        for host in HOSTS:
            frame = root / (host.stem + ".bmp")
            run = subprocess.run([*cli, "run", "--host", host, "--uikit", "--sysroot", sysroot,
                                  "--display", "360x780", "--frame", frame, "--tap", "0.5,0.5", app],
                                 capture_output=True, timeout=200)
            if (run.returncode, run.stdout, run.stderr) != (0, expected, b""):
                raise RuntimeError(f"TapLamp on {host.name}: {run!r}")
            with Image.open(frame) as image:
                rgb = image.convert("RGB")
            if rgb.size != (360, 780) or rgb.getpixel((90, 195)) != (255, 255, 0):
                raise RuntimeError(f"{host.name} did not light the lamp")
            if reference is not None and rgb.tobytes() != reference:
                raise RuntimeError("TapLamp RGB pixels differ")
            reference = rgb.tobytes()
        rgb.save(BUILD / "wsm-taplamp.png")
        print("Matched TapLamp touch callback and 360x780 RGB pixels")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sysroot", type=Path, help="also exercise dyld and the local iOS system libraries")
    parser.add_argument("--uikit", action="store_true", help="also compare TapLamp with a local UIKit sysroot")
    args = parser.parse_args()
    if args.uikit and not args.sysroot:
        parser.error("--uikit requires --sysroot")
    check("hello", ("two words", "中文"), 42, "Hello from ARM64 iOS!\ntwo words\n中文\n".encode())
    check("memory", code=17, stdout=b"AB", stderr=b"ok\n")
    check("anonshared", stdout=b"anon shared ok\n")
    check("machvm", stdout=b"MVM")
    check("mementry")
    check("remap")
    check("remap", ("x",))
    # These guests create files with O_EXCL. Give each host a clean home.
    for name, expected in (("sharedfile", b"shared file ok\n"), ("vnode", b"vnode ok\n"),
                           ("kqvnode", b"kqvnode ok\n")):
        for host in HOSTS:
            with tempfile.TemporaryDirectory() as folder:
                p = subprocess.run([host, "--home", folder, BUILD / name], capture_output=True, timeout=15)
                if (p.returncode, p.stdout, p.stderr) != (0, expected, b""):
                    raise RuntimeError(f"{host.name} failed {name}: {p!r}")
        print(f"Matched {name}")
    check("workinterval")
    check("ports", stdout=b"ipc ok\n")
    for fixture in ("rights", "notifications", "machwait", "portset", "mktimer", "portattrs"):
        check(fixture)
    image = HOSTS[1].with_name("cow")
    original = image.read_bytes()
    check(image)
    if image.read_bytes() != original:
        raise RuntimeError("guest writes changed the backing Mach-O")
    check_limits()
    check_pac()
    if args.sysroot:
        check_system(args.sysroot)
    if args.uikit:
        check_uikit(args.sysroot)
