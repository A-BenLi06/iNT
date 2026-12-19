"""Locate Darwin LLD or extract just rust-lld from a pinned Rust toolchain."""
import hashlib
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
CACHE = ROOT / ".cache"
URL = "https://static.rust-lang.org/dist/rustc-1.87.0-x86_64-pc-windows-msvc.tar.xz"
SHA256 = "4aa91aa69899eaf41c2643320ad1fc295a70dac60472cbab6ec4575c63c95f03"


def linker():
    if path := shutil.which("ld64.lld"):
        return [path]
    program = CACHE / "rust-lld.exe"
    CACHE.mkdir(exist_ok=True)
    if not program.exists():
        with tempfile.TemporaryDirectory(dir=CACHE) as tmp:
            archive = Path(tmp) / "rustc.tar.xz"
            print("Fetching LLVM linker from Rust 1.87.0", flush=True)
            with urllib.request.urlopen(URL, timeout=90) as response, archive.open("wb") as output:
                shutil.copyfileobj(response, output)
            with archive.open("rb") as source:
                if hashlib.file_digest(source, "sha256").hexdigest() != SHA256:
                    raise ValueError("Rust toolchain checksum mismatch")
            extracted = Path(tmp) / program.name
            with tarfile.open(archive, "r|xz") as tar:
                for member in tar:
                    if member.isfile() and member.name.endswith("/bin/rust-lld.exe"):
                        with tar.extractfile(member) as source, extracted.open("wb") as dest:
                            shutil.copyfileobj(source, dest)
                        break
            extracted.replace(program)
    return [program, "-flavor", "darwin"]


def build_frameworks(link):
    """Sign each embedded image independently for the guest's system dyld."""
    zig = ROOT / ".venv/Lib/site-packages/ziglang/zig.exe"
    folder = ROOT / "build/frameworks"
    folder.mkdir(exist_ok=True)
    for name in ("layer", "seed"):
        subprocess.run([zig, "clang", "-target", "arm64-apple-ios17.0", "-c", "-O2", "-ffreestanding",
                        "-mno-red-zone", "-fno-stack-protector", f"tests/frameworks/{name}.c",
                        "-o", folder / f"{name}.o"], cwd=ROOT, check=True)

    def signed(output, *args):
        subprocess.run([*link, "-adhoc_codesign", "-o", folder / output, *args, "tests/system/libSystem.tbd"],
                       cwd=ROOT, check=True)

    signed("seed.dylib", "-dylib", "-install_name", "@loader_path/seed.dylib", folder / "seed.o")
    for name, prefix, inputs in (
        ("direct", "@executable_path/Frameworks", ["build/init.o"]),
        ("rpath", "@rpath", ["build/init.o"]),
        ("nested", "@rpath", [folder / "layer.o", folder / "seed.dylib"]),
    ):
        dylib = f"{name}.dylib"
        signed(dylib, "-dylib", "-install_name", f"{prefix}/libadd.dylib", *inputs)
        rpaths = ["-rpath", "@executable_path/Frameworks"] if prefix == "@rpath" else []
        signed(name, "-e", "_main", *rpaths, "build/start.o", folder / dylib)


if __name__ == "__main__":
    link = [*linker(), "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0", "-fixup_chains"]
    build_frameworks(link)
    subprocess.run([*link, "-o", "build/system", "-e", "_main", "build/system.o",
                    "tests/system/libSystem.tbd", "tests/system/objc.tbd"], cwd=ROOT, check=True)
    subprocess.run([*link, "-adhoc_codesign", "-o", "build/signed-probe", "-e", "_main", "build/system.o",
                    "tests/system/libSystem.tbd", "tests/system/objc.tbd"], cwd=ROOT, check=True)
    subprocess.run([*link, "-o", "build/trampoline", "-e", "_main", "build/trampoline.o",
                    "tests/system/libSystem.tbd", "tests/system/objc.tbd"], cwd=ROOT, check=True)
    for sample in ("dispatch", "after", "mutex", "condition", "exclusive"):
        subprocess.run([*link, "-o", f"build/{sample}", "-e", "_main", f"build/{sample}.o",
                        "tests/system/dispatch.tbd"], cwd=ROOT, check=True)
    subprocess.run([*link, "-o", "build/runloop", "-e", "_main", "build/runloop.o",
                    "tests/system/libSystem.tbd", "tests/system/CoreFoundation.tbd"], cwd=ROOT, check=True)
    for sample in ("cas", "frontboard", "arenas", "account"):
        subprocess.run([*link, "-o", f"build/{sample}", "-e", "_main", f"build/{sample}.o",
                        "tests/system/libSystem.tbd"], cwd=ROOT, check=True)
    for sample in ("network", "netwait", "pthread", "interfaces"):
        subprocess.run([*link, "-o", f"build/{sample}", "-e", "_main", f"build/{sample}.o",
                        f"tests/system/{sample}.tbd"], cwd=ROOT, check=True)
    subprocess.run([*link, "-o", "build/present", "-e", "_main", "build/present.o", "build/submit.o",
                    "tests/system/libSystem.tbd"], cwd=ROOT, check=True)
    subprocess.run([*link, "-o", "build/graphics", "-e", "_main", "build/graphics.o",
                    "tests/system/libSystem.tbd", "tests/system/CoreGraphics.tbd"], cwd=ROOT, check=True)
    subprocess.run([*link, "-o", "build/display", "-e", "_main", "build/display.o",
                    "tests/system/libSystem.tbd", "tests/system/BackBoardServices.tbd"], cwd=ROOT, check=True)
    display = ["build/snapshot.o", "build/submit.o", "tests/system/UIKit.tbd", "tests/system/CoreGraphics.tbd"]
    window = [*display, "build/touch.o", "tests/system/CoreFoundation.tbd",
              "tests/system/IOKit.tbd", "tests/system/BackBoardServices.tbd"]
    for sample, frameworks in (("foundation", []), ("bundle", []), ("persistence", []),
                               ("defaults", ["tests/system/CoreFoundation.tbd"]), ("listing", []),
                               ("uikit", window),
                               ("views", [*display, "tests/system/BackBoardServices.tbd"]),
                               ("symbol", ["tests/system/UIKit.tbd"]),
                               ("offscreen", ["tests/system/UIKit.tbd"])):
        subprocess.run([*link, "-o", f"build/{sample}", "-e", "_main", f"build/{sample}.o",
                        "tests/system/libSystem.tbd", "tests/system/objc.tbd", "tests/system/Foundation.tbd",
                        *frameworks], cwd=ROOT, check=True)
    subprocess.run([*link, "-o", "build/stream", "-e", "_main", "build/stream.o",
                    "tests/system/network.tbd", "tests/system/objc.tbd",
                    "third_party/ioswine/EditProbe/Foundation.tbd", "tests/system/stream.tbd"],
                   cwd=ROOT, check=True)
    subprocess.run([*link, "-o", "build/urlsession", "-e", "_main", "build/urlsession.o",
                    "tests/system/urlsession.tbd", "tests/system/trust.tbd", "tests/system/stream.tbd",
                    "third_party/ioswine/EditProbe/Foundation.tbd", "third_party/ioswine/TapLamp/libobjc.tbd",
                    "third_party/ioswine/TapLamp/libSystem.tbd"], cwd=ROOT, check=True)
    subprocess.run([*link, "-o", "build/trust", "-e", "_main", "build/trust.o",
                    "tests/system/trust.tbd", "tests/system/objc.tbd",
                    "third_party/ioswine/EditProbe/Foundation.tbd", "tests/system/stream.tbd",
                    "third_party/ioswine/TapLamp/libSystem.tbd"], cwd=ROOT, check=True)
    # Reuse the executable remap fixture with the synthetic 16 KiB cache.
    # Its normal Zig link imports libSystem, absent from this tiny cache.
    subprocess.run([*link, "-o", "build/cache-remap", "-e", "_main", "build/remap.o"],
                   cwd=ROOT, check=True)
    for sample in ("cache", "cacheprotect", "media"):
        subprocess.run([*link, "-o", f"build/{sample}", "-e", "_main", f"build/{sample}.o"],
                       cwd=ROOT, check=True)
    subprocess.run([*link, "-dylib", "-o", "build/libcached.dylib", "-install_name",
                    "/usr/lib/libcached.dylib", "build/init.o"], cwd=ROOT, check=True)
    subprocess.run([*link, "-o", "build/cache-start", "-e", "_main", "build/start.o",
                    "build/libcached.dylib"], cwd=ROOT, check=True)
    subprocess.run([*link, "-o", "build/chain", "-e", "_main", "build/import.o",
                    "tests/framework/add.tbd"], cwd=ROOT, check=True)
    subprocess.run([*link, "-o", "build/pac-template", "-e", "_main", "build/arm64e.o",
                    "tests/framework/add.tbd"], cwd=ROOT, check=True)
    subprocess.run([*link, "-dylib", "-o", "build/libinit.dylib", "-install_name",
                    "@rpath/libadd.dylib", "build/init.o"], cwd=ROOT, check=True)
    subprocess.run([*link, "-o", "build/start", "-e", "_main", "-rpath",
                    "@executable_path/Frameworks", "build/start.o", "tests/framework/rpath.tbd"],
                   cwd=ROOT, check=True)
