"""Link the guest UIKit display and input bridge against the iOS system frameworks."""
import argparse
from pathlib import Path
import subprocess
import tempfile

from ld64 import ROOT, linker

BUILD = ROOT / "build"
ZIG = ROOT / ".venv/Lib/site-packages/ziglang"


def build_library(name, sources, inputs, flags=(), *, executable=False,
                  output_directory=BUILD / "Runtime", zig=ZIG / "zig.exe", darwin_linker=None):
    output = output_directory.resolve() / name
    output.parent.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        objects = []
        binary = Path(tmp) / output.name
        for unit in sources:
            obj = Path(tmp) / (Path(unit).stem + ".o")
            subprocess.run([zig, "clang", "-target", "arm64-apple-ios17.0",
                            "-isystem", zig.parent / "lib/include", "-ffreestanding", "-fblocks",
                            "-mno-red-zone", "-fno-stack-protector", "-O2", *flags, "-c", unit,
                            "-o", obj], cwd=ROOT, check=True)
            objects.append(obj)
        kind = ["-e", "_main"] if executable else ["-dylib", "-install_name", f"/Runtime/{name}"]
        link = [darwin_linker, "-flavor", "darwin"] if darwin_linker else linker()
        subprocess.run([*link, "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                        *kind, "-fixup_chains",
                        "-adhoc_codesign", "-o", binary, *objects, *inputs],
                       cwd=ROOT, check=True)
        binary.replace(output)
    print(f"Built {output}")


def build_pasteboard(*, worker_only=False, **tools):
    pasted = ROOT / "third_party/ioswine/pasted"
    sources = ["src/guest/pasteboard.m", pasted / "provider.m"]
    inputs = sorted((pasted / "stubs").glob("*.tbd"))
    flags = ["-fobjc-arc", "-I", pasted]
    if not worker_only:
        build_library("iUWPPasteboard.dylib", sources, inputs, [*flags, "-fvisibility=hidden"], **tools)
    build_library("iUWPPasted", sources, inputs, [*flags, "-DIUWP_PASTED_WORKER"], executable=True, **tools)


def build():
    frameworks = ("libSystem", "objc", "Foundation", "bridge", "CoreFoundation", "CoreGraphics",
                  "IOKit", "BackBoardServices", "QuartzCore")
    units = ("uikit", "compositor", "picker", "photos", "scroll", "webkit", "groups")
    build_library("iUWPUIKit.dylib", [f"src/guest/{unit}.m" for unit in units],
                  ["build/submit.o", "build/snapshot.o", "build/touch.o", "build/keyboard.o",
                   *(f"tests/system/{name}.tbd" for name in frameworks)])
    build_pasteboard()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pasted-worker", action="store_true")
    parser.add_argument("--output-directory", type=Path)
    parser.add_argument("--zig", type=Path)
    parser.add_argument("--rust-lld", type=Path)
    options = parser.parse_args()
    if options.pasted_worker:
        build_pasteboard(worker_only=True, output_directory=options.output_directory or BUILD / "Runtime",
                         zig=(options.zig or ZIG / "zig.exe").resolve(),
                         darwin_linker=options.rust_lld.resolve() if options.rust_lld else None)
    elif options.output_directory or options.zig or options.rust_lld:
        parser.error("tool and output overrides require --pasted-worker")
    else:
        build()
