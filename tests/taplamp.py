"""Build the unchanged ioswine TapLamp app with Zig Clang and Darwin LLD."""
import hashlib
from pathlib import Path
import plistlib
import struct
import subprocess
import tempfile
import zipfile

from ld64 import ROOT, linker

SOURCE = ROOT / "third_party/ioswine/TapLamp"
BUILD = ROOT / "build"
ZIG = ROOT / ".venv/Lib/site-packages/ziglang/zig.exe"

# Pin the app inputs independently of the compiler and linker versions.
UPSTREAM = {
    "main.m": "46667022d03bf397fb3bf2da3470bcea9bc620ade6a6d1c022169439234867e8",
    "UIKitAPI.h": "2b7c965368b4fce4ced9a6e66f26290f6d72b0e08a4548c872622c92d68bde4d",
    "Info.plist": "73038de7641c07405cb3dfe7e75b7d9bd0f928a96cbb50b1b4681964b082a9ae",
}


def check_image(image):
    magic, cpu, subtype, kind, count = struct.unpack_from("<5I", image)
    if (magic, cpu, subtype, kind) != (0xfeedfacf, 0x100000c, 0, 2):
        raise ValueError("expected an ARM64 Mach-O executable")
    if b"iuwp" in image.lower() or b"_ioswine_" in image:
        raise ValueError("executable references a host bridge")
    libraries = set()
    offset = 32
    for _ in range(count):
        cmd, size = struct.unpack_from("<II", image, offset)
        if size < 8 or offset + size > len(image):
            raise ValueError("invalid Mach-O load command")
        if cmd == 0xc:  # LC_LOAD_DYLIB
            start = offset + struct.unpack_from("<I", image, offset + 8)[0]
            libraries.add(image[start:image.index(b"\0", start, offset + size)].decode())
        offset += size
    if libraries != {"/System/Library/Frameworks/UIKit.framework/UIKit",
                     "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation",
                     "/usr/lib/libobjc.A.dylib", "/usr/lib/libSystem.B.dylib"}:
        raise ValueError(f"unexpected linked libraries {sorted(libraries)}")


def build():
    for name, digest in UPSTREAM.items():
        if hashlib.sha256((SOURCE / name).read_bytes()).hexdigest() != digest:
            raise ValueError(f"{name} differs from the upstream TapLamp fixture")
    info = (SOURCE / "Info.plist").read_bytes()
    name = plistlib.loads(info)["CFBundleExecutable"]
    BUILD.mkdir(exist_ok=True)
    output = BUILD / f"{name}.ipa"
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        obj = Path(tmp) / f"{name}.o"
        exe = Path(tmp) / name
        subprocess.run([ZIG, "clang", "-target", "arm64-apple-ios17.0", "-ffreestanding", "-nostdlib",
                        "-fno-stack-protector", "-fblocks", "-O2", "-fobjc-arc", "-c",
                        "main.m", "-o", obj], cwd=SOURCE, check=True)
        subprocess.run([*linker(), "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                        "-fixup_chains", "-e", "_main", "-o", exe, obj, "UIKit.tbd", "libobjc.tbd",
                        "CoreFoundation.tbd", "libSystem.tbd"], cwd=SOURCE, check=True)
        image = exe.read_bytes()
        check_image(image)
        ipa = Path(tmp) / output.name
        with zipfile.ZipFile(ipa, "w") as archive:
            for filename, data, mode in ((name, image, 0o100755), ("Info.plist", info, 0o100644)):
                member = zipfile.ZipInfo(f"Payload/{name}.app/{filename}")
                member.create_system = 3
                member.external_attr = mode << 16
                archive.writestr(member, data, compress_type=zipfile.ZIP_DEFLATED)
        ipa.replace(output)
    print(f"Built {output}")


if __name__ == "__main__":
    try:
        build()
    except (OSError, ValueError, struct.error, subprocess.CalledProcessError) as error:
        raise SystemExit(f"TapLamp build failed: {error}") from error
