"""Link the guest UIKit display and input bridge against the iOS system frameworks."""
from pathlib import Path
import subprocess
import tempfile

from ld64 import ROOT, linker

BUILD = ROOT / "build"
ZIG = ROOT / ".venv/Lib/site-packages/ziglang"


def build():
    output = BUILD / "Runtime/iUWPUIKit.dylib"
    output.parent.mkdir(exist_ok=True, parents=True)
    frameworks = ("libSystem", "objc", "Foundation", "bridge", "CoreFoundation", "CoreGraphics",
                  "IOKit", "BackBoardServices", "QuartzCore")
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        objects = []
        dylib = Path(tmp) / output.name
        for unit in ("uikit", "compositor", "picker", "photos", "scroll", "webkit"):
            obj = Path(tmp) / f"{unit}.o"
            subprocess.run([ZIG / "zig.exe", "clang", "-target", "arm64-apple-ios17.0",
                            "-isystem", ZIG / "lib/include", "-ffreestanding", "-fblocks",
                            "-mno-red-zone", "-fno-stack-protector", "-O2", "-c", f"src/guest/{unit}.m",
                            "-o", obj], cwd=ROOT, check=True)
            objects.append(obj)
        subprocess.run([*linker(), "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                        "-dylib", "-install_name", "/Runtime/iUWPUIKit.dylib", "-fixup_chains",
                        "-adhoc_codesign", "-o", dylib, *objects, "build/submit.o", "build/snapshot.o",
                        "build/touch.o", "build/keyboard.o", *(f"tests/system/{name}.tbd" for name in frameworks)],
                       cwd=ROOT, check=True)
        dylib.replace(output)
    print(f"Built {output}")


if __name__ == "__main__":
    build()
