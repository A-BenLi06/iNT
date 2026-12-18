"""Link the guest UIKit display and input bridge against the iOS system frameworks."""
from pathlib import Path
import subprocess
import tempfile

from ld64 import ROOT, linker

BUILD = ROOT / "build"
ZIG = ROOT / ".venv/Lib/site-packages/ziglang"


def build_library(name, sources, inputs, flags=()):
    output = BUILD / "Runtime" / name
    output.parent.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        objects = []
        dylib = Path(tmp) / output.name
        for unit in sources:
            obj = Path(tmp) / (Path(unit).stem + ".o")
            subprocess.run([ZIG / "zig.exe", "clang", "-target", "arm64-apple-ios17.0",
                            "-isystem", ZIG / "lib/include", "-ffreestanding", "-fblocks",
                            "-mno-red-zone", "-fno-stack-protector", "-O2", *flags, "-c", unit,
                            "-o", obj], cwd=ROOT, check=True)
            objects.append(obj)
        subprocess.run([*linker(), "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                        "-dylib", "-install_name", f"/Runtime/{name}", "-fixup_chains",
                        "-adhoc_codesign", "-o", dylib, *objects, *inputs],
                       cwd=ROOT, check=True)
        dylib.replace(output)
    print(f"Built {output}")


def build_pasteboard():
    pasted = ROOT / "third_party/ioswine/pasted"
    build_library("iUWPPasteboard.dylib",
                  ["src/guest/pasteboard.m", pasted / "provider.m"],
                  sorted((pasted / "stubs").glob("*.tbd")), ["-fobjc-arc", "-fvisibility=hidden", "-I", pasted])


def build():
    frameworks = ("libSystem", "objc", "Foundation", "bridge", "CoreFoundation", "CoreGraphics",
                  "IOKit", "BackBoardServices", "QuartzCore")
    units = ("uikit", "compositor", "picker", "photos", "scroll", "webkit", "groups")
    build_library("iUWPUIKit.dylib", [f"src/guest/{unit}.m" for unit in units],
                  ["build/submit.o", "build/snapshot.o", "build/touch.o", "build/keyboard.o",
                   *(f"tests/system/{name}.tbd" for name in frameworks)])
    build_pasteboard()


if __name__ == "__main__":
    build()
